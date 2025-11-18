#include "preprocess/preprocess.hpp"
#include "options.hpp"
#include <thread>
#include <vector>
#include <mutex>
#include <atomic>
#include <random>
#include <memory>
#include <chrono>
#include <future>
#include <algorithm>
#include <limits>
#include <cassert>
#include <cstdlib>
#include "solvers/yalsat.hpp"
#include "preprocess/sbva/StructuredBva.hpp"

struct ls_phase {
    std::vector<int> assignment;
    int quality; // smaller is better (unsatisfied clauses)
};

class ParallelPreprocess {
private:
    preprocess* pre;
    std::vector<std::unique_ptr<YalsatSolver>> yalsat_solvers;
    // random
    std::mt19937 engine{std::random_device{}()};
    std::uniform_int_distribution<int> uniform{1, 100};
    std::mutex phase_mutex;
    std::vector<ls_phase> phase_pool;
    unsigned phaseVarCount = 0;
    bool phases_mapped = false;

    void store_phase(const std::vector<int>& phase, int quality) {
        assert(phase.size() == phaseVarCount + 1 && quality >= 0);
        std::lock_guard<std::mutex> lock(phase_mutex);
        phase_pool.push_back({phase, quality});
    }
    
public:

    std::vector<std::vector<int>> clauses;
    unsigned varCount = 0;

    ParallelPreprocess() {
        pre = new preprocess();
    }
    ~ParallelPreprocess() {
        delete pre;
    }

    preprocess* get_preprocess() {
        return pre;
    }

    std::vector<std::unique_ptr<YalsatSolver>>& get_yalsat_solvers() {
        return yalsat_solvers;
    }

    const std::vector<ls_phase>& get_phase_pool() const {
        return phase_pool;
    }

    unsigned get_phase_var_count() const {
        return phaseVarCount;
    }

    void map_phase_pool_to_simplified() {
        std::lock_guard<std::mutex> lock(phase_mutex);
        if (phases_mapped) return;
        if (!pre) return;
        if (phase_pool.empty()) {
            phaseVarCount = pre->vars;
            phases_mapped = true;
            return;
        }
        if (pre->vars == 0 || pre->orivars == 0) return;
        for (auto& entry : phase_pool) {
            assert(entry.assignment.size() == static_cast<size_t>(pre->orivars + 1));
            std::vector<int> mapped(pre->vars + 1, 1);
            for (int i = 1; i <= pre->orivars; ++i) {
                int lit = pre->mapto[i];
                if (!lit) continue;
                int target = std::abs(lit);
                assert(target <= pre->vars);
                int sign = lit > 0 ? 1 : -1;
                mapped[target] = entry.assignment[i] * sign;
            }
            entry.assignment = std::move(mapped);
            for (int i = 1; i <= pre->vars; i++)
                assert(entry.assignment[i] == 1 || entry.assignment[i] == -1);
        }
        phaseVarCount = pre->vars;
        phases_mapped = true;
    }
    
    int perform_preprocess(const char* filename) {
        pre->read_file(filename);
        if(OPT(yalsat) && pre->clauses > 1e6) {
            OPT(yalsat) = 0;
        }

        if(OPT(yalsat)) {
            return do_parallel_preprocess(filename);
        } else {
            return do_serial_preprocess(filename, 1);
        }
    }

    int do_sbva_preprocess(int timeout, int num_sbva_threads, int &res) {
        if(pre->clauses < 1e8) {
            //copy clauses
            clauses.clear();
            for(int i=1; i<pre->clause.size(); i++) {
                clauses.push_back(std::vector<int>());
                for(int j=0; j<pre->clause[i].size(); j++) {
                    clauses.back().push_back(pre->clause[i][j]);
                }
            }
            std::vector<std::shared_ptr<StructuredBVA>> sbva_instances;
            std::vector<std::thread> sbva_threads;
            std::atomic<bool> timeout_reached(false);

            for(int i=0; i<num_sbva_threads; i++) {
                auto sbva = std::make_shared<StructuredBVA>(num_sbva_threads + i);
                sbva->diversify(engine, uniform);
                sbva->printParameters();
                sbva_instances.push_back(sbva);
            }
            
            // 创建多个SBVA实例和线程
            for(int i=0; i<num_sbva_threads; i++) {
                sbva_threads.push_back(std::thread([this, i, &sbva_instances, num_sbva_threads]() {
                    auto sbva = sbva_instances[i];
                    sbva->addInitialClauses(clauses, pre->vars);
                    sbva->run();
                    sbva->printStatistics();
                }));
            }
            
            // 设置超时
            auto timeout_t = std::chrono::seconds(timeout);
            std::chrono::system_clock::time_point start = std::chrono::system_clock::now();
            
            // 等待线程完成或超时
            std::thread timeout_thread([&]() {
                while(!timeout_reached.load() && 
                      std::chrono::system_clock::now() - start < timeout_t) {
                    std::this_thread::sleep_for(std::chrono::milliseconds(100));
                    if(res != 0) {
                        for(auto& sbva : sbva_instances) {
                            sbva->setInterrupt();
                        }
                        break;
                    }
                }
                
                // 如果超时且还有线程在运行，中断它们
                if(std::chrono::system_clock::now() - start >= timeout_t) {
                    timeout_reached.store(true);
                    for(auto& sbva : sbva_instances) {
                        sbva->setInterrupt();
                    }
                }
            });
            
            for(auto& t : sbva_threads) {
                if(t.joinable()) {
                    t.join();
                }
            }
            
            timeout_reached.store(true);
            if(timeout_thread.joinable()) {
                timeout_thread.join();
            }
            
            if(!sbva_instances.empty()) {
                auto best_sbva_it = std::max_element(
                    sbva_instances.begin(), 
                    sbva_instances.end(), 
                    [](const std::shared_ptr<StructuredBVA>& a, const std::shared_ptr<StructuredBVA>& b) {
                        return a->getNbClausesDeleted() < b->getNbClausesDeleted();
                    }
                );
                
                if(best_sbva_it != sbva_instances.end()) {
                    auto best_sbva = *best_sbva_it;
                    if(best_sbva->isInitialized() && best_sbva->getClausesCount() > 0) {
                        clauses = std::move(best_sbva->getClauses());
                        varCount = best_sbva->getVariablesCount();
                        return 1;
                    }
                }
            }
            
            varCount = pre->vars;
        } else {
            varCount = pre->vars;
        }
        return 0;
    }

    int do_serial_preprocess(const char* filename, int use_preprocess) {
        // pre->read_file(filename);
        int preprocess_result = pre->do_preprocess(use_preprocess);
        return preprocess_result;
    }

    int do_parallel_preprocess(const char* filename) {        
        int num_threads = OPT(threads);
        if (num_threads <= 1) {
            num_threads = 2;
        }
        const int num_ls_threads = num_threads - 1;
        const int yalsat_rounds = std::max(1, OPT(yalsat_rounds));

        yalsat_solvers.clear();
        yalsat_solvers.reserve(num_ls_threads);
        for (int i = 0; i < num_ls_threads; i++) {
            yalsat_solvers.push_back(std::make_unique<YalsatSolver>(i));
        }

        phase_pool.clear();
        phases_mapped = false;
        phaseVarCount = 0;
        clauses.clear();
        assert(pre->clause.size() == pre->clauses + 1);
        if (pre->clause.size() > 1) {
            clauses.reserve(pre->clause.size() - 1);
        }
        for (size_t i = 1; i < pre->clause.size(); i++) {
            std::vector<int> clause;
            clause.reserve(pre->clause[i].size());
            for (int j = 0; j < pre->clause[i].size(); ++j) {
                clause.push_back(pre->clause[i][j]);
            }
            clauses.push_back(std::move(clause));
        }
        int tmp_varCount = pre->orivars;
        phaseVarCount = pre->orivars;

        int preprocess_result = 0;

        bool circuit_ran = false;
        if (pre->vars <= 1e5 && pre->clauses <= 1e6) {
            circuit_ran = true;
            int circuit_res = pre->preprocess_circuit();
            if (circuit_res == 10 || circuit_res == 20) {
                pre->release();
                return circuit_res;
            }
            pre->set_skip_circuit_phase(true);
        } else {
            pre->set_skip_circuit_phase(false);
        }

        std::thread preprocess_thread([this, &preprocess_result]() {
            preprocess_result = pre->do_preprocess(1);
        });

        std::vector<unsigned long long> base_seeds(num_ls_threads);
        std::random_device rd;
        for (int i = 0; i < num_ls_threads; i++) {
            base_seeds[i] = (static_cast<unsigned long long>(rd()) << 1) ^ (i + 1);
        }

        const int round_time_s = std::max(0, OPT(yalsat_round_time));
        const auto round_time_limit = std::chrono::milliseconds(static_cast<long long>(round_time_s) * 1000ll);
        std::vector<std::thread> yalsat_threads;
        yalsat_threads.reserve(num_ls_threads);
        for (int i = 0; i < num_ls_threads; i++) {
            yalsat_threads.emplace_back([this, i, yalsat_rounds, seed = base_seeds[i], round_time_limit, tmp_varCount, &preprocess_result]() mutable {
                auto solver = yalsat_solvers[i].get();
                std::mt19937 local_rng(seed);
                std::uniform_int_distribution<int> bit(0, 1);

                int best_min_unsat = std::numeric_limits<int>::max();
                std::vector<int> thread_best_phase;
                const unsigned local_var_count = tmp_varCount;

                for (int round = 0; round < yalsat_rounds; round++) {
                    solver->reset();
                    solver->read_from_vector(clauses, static_cast<int>(local_var_count));
                    solver->setRandomSeed(local_rng());

                    if (local_var_count > 0) {
                        std::vector<int> init_phase(local_var_count + 1, 1);
                        for (unsigned v = 1; v <= local_var_count; v++) {
                            init_phase[v] = bit(local_rng) ? 1 : -1;
                        }
                        solver->set_initial_phase(init_phase);
                    }

                    if (round_time_limit.count() > 0) {
                        solver->solve_with_timeout(round_time_limit);
                    } else {
                        solver->solve();
                    }
                    solver->checkAndUpdateBestPhase();

                    if (!solver->best_phase.empty()) {
                        std::vector<int> current_phase = solver->best_phase;
                        store_phase(current_phase, solver->min_unsat);
                        if (solver->min_unsat >= 0 && solver->min_unsat < best_min_unsat) {
                            best_min_unsat = solver->min_unsat;
                            thread_best_phase = std::move(current_phase);
                        }
                    }

                    if (preprocess_result == 10 || preprocess_result == 20) {
                        break;
                    }
                }

                solver->best_phase.clear();
                solver->min_unsat = -1;
            });
        }
        preprocess_thread.join();
        
        for (auto& t : yalsat_threads) {
            if (t.joinable()) {
                t.join();
            }
        }
        if (preprocess_result == 10 || preprocess_result == 20) {
            printf("c preprocess finished, res = %d\n", preprocess_result);
        }
        return preprocess_result;
    }
};
