#include "../preprocess/preprocess.hpp"
#include "parellel_pre.hpp"
#include "prs.hpp"
#include <chrono>
#include <thread>
#include <algorithm>
#include <limits>

static std::vector<std::vector<int>> select_ls_phases(ParallelPreprocess& pp,
                                                      int nbKissat,
                                                      bool ls_enabled,
                                                      int max_threads) {
    std::vector<std::vector<int>> result;
    const auto& phase_pool = pp.get_phase_pool();
    if (!ls_enabled || phase_pool.empty() || pp.clauses.empty() || nbKissat <= 0) {
        return result;
    }

    const unsigned vars = pp.get_phase_var_count();
    if (vars == 0) return result;
    const int clause_count = std::max(1, static_cast<int>(pp.clauses.size()));

    std::vector<size_t> candidate_indices;
    candidate_indices.reserve(phase_pool.size());
    for (size_t idx = 0; idx < phase_pool.size(); ++idx) {
        const auto& entry = phase_pool[idx];
        assert(entry.assignment.size() == vars + 1);
        assert(entry.quality >= 0 && entry.quality <= clause_count);
        candidate_indices.push_back(idx);
    }

    const size_t candidate_count = candidate_indices.size();
    const size_t target = std::min(static_cast<size_t>(nbKissat), candidate_count);
    if (!target) return result;

    std::vector<double> normalized_quality(candidate_count);
    for (size_t i = 0; i < candidate_count; ++i) {
        normalized_quality[i] =
            static_cast<double>(phase_pool[candidate_indices[i]].quality) / clause_count;
    }

    std::vector<double> diff_matrix(candidate_count * candidate_count, 0.0);
    auto diff_index = [&](size_t a, size_t b) -> double& {
        return diff_matrix[a * candidate_count + b];
    };

    auto compute_pair_diff = [&](size_t ai, size_t bi) {
        const auto& lhs = phase_pool[candidate_indices[ai]].assignment;
        const auto& rhs = phase_pool[candidate_indices[bi]].assignment;
        unsigned diff = 0;
        for (unsigned v = 1; v <= vars; ++v) {
            if (lhs[v] != rhs[v]) diff++;
        }
        double val = diff / static_cast<double>(vars);
        diff_index(ai, bi) = val;
        diff_index(bi, ai) = val;
    };

    unsigned workers = static_cast<unsigned>(std::max(1, max_threads));
    workers = std::min<unsigned>(workers, candidate_count);
    const size_t chunk = (candidate_count + workers - 1) / workers;
    std::vector<std::thread> threads;
    threads.reserve(workers);
    for (unsigned w = 0; w < workers; ++w) {
        size_t begin = w * chunk;
        if (begin >= candidate_count) break;
        size_t end = std::min(candidate_count, begin + chunk);
        threads.emplace_back([begin, end, candidate_count, compute_pair_diff]() {
            for (size_t i = begin; i < end; ++i) {
                for (size_t j = i + 1; j < candidate_count; ++j) {
                    compute_pair_diff(i, j);
                }
            }
        });
    }
    for (auto& t : threads) t.join();

    const double diversity_weight = 0.35;
    std::vector<bool> used(candidate_count, false);
    std::vector<size_t> selected_indices;
    selected_indices.reserve(target);

    size_t first_idx = std::distance(
        normalized_quality.begin(),
        std::min_element(normalized_quality.begin(), normalized_quality.end()));
    used[first_idx] = true;
    selected_indices.push_back(first_idx);
    for (size_t i = 0; i < candidate_count; ++i) {
        if (diff_index(i, first_idx) < 0.1) used[i] = true;
    }

    while (selected_indices.size() < target) {
        int best_idx = -1;
        double best_score = std::numeric_limits<double>::infinity();
        for (size_t i = 0; i < candidate_count; ++i) {
            if (used[i]) continue;
            double avg_diff = 0.0;
            for (size_t sel : selected_indices) {
                avg_diff += diff_index(i, sel);
            }
            avg_diff /= selected_indices.size();
            double score = (1.0 - diversity_weight) * normalized_quality[i]
                         - diversity_weight * avg_diff;
            if (score < best_score) {
                best_score = score;
                best_idx = static_cast<int>(i);
            }
        }
        if (best_idx == -1) break;
        used[best_idx] = true;
        for (size_t i = 0; i < candidate_count; ++i) {
            if (diff_index(i, best_idx) < 0.1) used[i] = true;
        }
        selected_indices.push_back(static_cast<size_t>(best_idx));
    }

    for (size_t idx : selected_indices) {
        result.push_back(phase_pool[candidate_indices[idx]].assignment);
    }

    preprocess* pre = pp.get_preprocess();
    auto count_unsatisfied = [&](const std::vector<int>& phase) {
        if (!pre) return 0;
        int unsat = 0;
        for (int ci = 1; ci <= pre->clauses; ++ci) {
            const auto& clause = pre->clause[ci];
            bool satisfied = false;
            for (int j = 0; j < clause.size(); j++) {
                int lit = clause[j];
                int var = std::abs(lit);
                assert(var < phase.size());
                int val = phase[var];
                if ((lit > 0 && val > 0) || (lit < 0 && val < 0)) {
                    satisfied = true;
                    break;
                }
            }
            if (!satisfied) unsat++;
        }
        return unsat;
    };

    for (size_t i = 0; i < result.size(); ++i) {
        int unsat = count_unsatisfied(result[i]);
    }

    return result;
}

int PRS::solve(const char* filename) {
    auto start_time = std::chrono::steady_clock::now();

    int nbPrsYalsat = OPT(ls_warm);
    int nbSbvaYalsat = OPT(ls_warm);
    if (OPT(threads) <= 8) {
        nbPrsYalsat = nbSbvaYalsat = 0;
    }
    int nbYalsat = nbPrsYalsat + nbSbvaYalsat;
    int nbSbvaKissat = OPT(sbva_cores);
    int nbPrsKissat = OPT(threads) - OPT(sbva_cores) - nbYalsat;
    int nbKissat = nbPrsKissat + nbSbvaKissat;

    ParallelPreprocess pp;
    int res = pp.perform_preprocess(filename);
    if (res == 20) return 20; // UNSAT
    else if (res == 10) { // SAT
        for (int i = 1; i <= pp.get_preprocess()->vars; i++) {
            model.push(pp.get_preprocess()->model[i]);
        }
        return 10;
    }

    bool big_instance = false;
    if (pp.get_preprocess()->clauses > 33554431) {
        if (nbPrsYalsat > 0 && nbSbvaYalsat > 0) {
            nbPrsKissat += nbPrsYalsat;
            nbSbvaKissat += nbSbvaYalsat;
            nbKissat += nbPrsYalsat + nbSbvaYalsat;
            nbPrsYalsat = nbSbvaYalsat = nbYalsat = 0;
        }

        nbPrsKissat += nbSbvaKissat;
        nbSbvaKissat = 0;
    }


    last_share_times.resize(OPT(threads));    
    buckets.resize(OPT(threads));
    
    for (auto solver : solvers) {
        if (solver) delete solver;
    }
    solvers.clear();
    
    for (auto solver : yalsat_solvers) {
        if (solver) delete solver;
    }
    yalsat_solvers.clear();

    for (int i = 0; i < nbKissat; i++) {
        solvers.push_back(new KissatSolver(i, OPT(sharing), OPT(filter_clauses), OPT(filter_lbd_limit)));
        solvers[i]->setExportCallback([this](int id, std::vector<std::shared_ptr<Clause>>& clauses) {
            this->export_callback(id, clauses);
        });
    }

    pp.map_phase_pool_to_simplified();
    std::vector<std::vector<int>> selected_ls_phases = select_ls_phases(pp, nbKissat / 3, OPT(yalsat), OPT(threads));

    for (int i = 0; i < nbYalsat; i++) {
        yalsat_solvers.push_back(new YalsatSolver(i));
    }
    
    configure_solvers();
    int cnts = 0;
    for (int i = 0; i < nbPrsKissat; i ++) {
        if (cnts < selected_ls_phases.size() && solvers[i]->getDiversifyGroup() == 10) {
            solvers[i]->setBestPhase(selected_ls_phases[cnts].data());
            cnts++;
        } else {
            solvers[i]->setBestPhase(nullptr);
        }
    }

    for (int i = 0; i < nbPrsKissat; i++) {
        read_futures.push_back(std::async(std::launch::async, [this, i, &pp]() {
            solvers[i]->read_from_proprocess(pp.get_preprocess());
            return 0;
        }));
    }
    for (int i = 0; i < nbPrsKissat; i++) {
        read_futures[i].wait();
    }
    read_futures.clear();
    
    for (int i = 0; i < nbPrsYalsat; i++) {
        read_futures.push_back(std::async(std::launch::async, [this, i, &pp]() {
            yalsat_solvers[i]->read_from_proprocess(pp.get_preprocess());
            return 0;
        }));
    }
    // 等待所有PRS-Yalsat读取完成
    for (int i = 0; i < nbPrsYalsat; i++) {
        read_futures[i].wait();
    }
    read_futures.clear();

    for (int i=0; i<nbPrsKissat; i++) {
        kissat_futures.push_back(std::async(std::launch::async, [this, i]() {
            return solvers[i]->solve();
        }));
    }    
    for (int i=0; i<nbPrsYalsat; i++) {
        yalsat_futures.push_back(std::async(std::launch::async, [this, i]() {
            return yalsat_solvers[i]->solve();
        }));
    }

    int sbva_timeout = OPT(sbva_time);

    res = 0;
    sbva_future = std::async(std::launch::async, [this, &pp, nbSbvaKissat, nbSbvaYalsat, &res, sbva_timeout]() {
        return pp.do_sbva_preprocess(sbva_timeout, nbSbvaKissat + nbSbvaYalsat, res); // 原函数不接受超时参数
    });

    // 设置SBVA超时
    auto sbva_start_time = std::chrono::steady_clock::now();

    int completed_thread = -1;
    bool any_success = false;
    
    bool sbva_completed = false;
    preprocess* pre = pp.get_preprocess();

    while(!any_success) {
        for (int i = 0; i < nbPrsKissat && !any_success; i++) {
            if (kissat_futures[i].valid()) {
                auto status = kissat_futures[i].wait_for(std::chrono::milliseconds(100));
                if (status == std::future_status::ready) {
                    res = kissat_futures[i].get();
                    if (res != 0) {
                        printf("c problem solved by PRS-Kissat thread %d\n", i);
                        completed_thread = i;
                        any_success = true;
                        
                        if (res == 10) {
                            model.clear();
                            for (int j = 1; j <= pre->vars; j++) {
                                model.push(solvers[i]->getValue(j));
                            }
                        }
                        break;
                    }
                }
            }
        }

        for (int i = 0; i < nbPrsYalsat && !any_success; i++) {
            if (yalsat_futures[i].valid()) {
                auto status = yalsat_futures[i].wait_for(std::chrono::milliseconds(100));
                if (status == std::future_status::ready) {
                    res = yalsat_futures[i].get();
                    if (res != 0) {
                        printf("c problem solved by PRS-Yalsat thread %d\n", i);
                        any_success = true;
                        
                        if (res == 10) {
                            model.clear();
                            for (int j = 1; j <= pre->vars; j++) {
                                model.push(yalsat_solvers[i]->getValue(j));
                            }
                        }
                        break;
                    }
                }
            }
        }

        if (!sbva_completed) {
            auto current_time = std::chrono::steady_clock::now();
            auto elapsed_seconds = std::chrono::duration_cast<std::chrono::seconds>(
                current_time - sbva_start_time).count();
            
            auto sbva_status = sbva_future.wait_for(std::chrono::milliseconds(100));
            if (sbva_status == std::future_status::ready) {
                int sbva_res = sbva_future.get();
                sbva_completed = true;
                
                if (sbva_res == 0) {
                    for (int i = nbPrsKissat; i < nbPrsKissat + nbSbvaKissat; i++) {
                        kissat_futures.push_back(std::async(std::launch::async, [this, i, pre]() {
                            solvers[i]->read_from_proprocess(pre);
                            return solvers[i]->solve();
                        }));
                    }
                    for (int i = nbPrsYalsat; i < nbPrsYalsat + nbSbvaYalsat; i++) {
                        yalsat_futures.push_back(std::async(std::launch::async, [this, i, pre]() {
                            yalsat_solvers[i]->read_from_proprocess(pre);
                            return yalsat_solvers[i]->solve();
                        }));
                    }
                } else {
                    for (int i = nbPrsKissat; i < nbPrsKissat + nbSbvaKissat; i++) {
                        kissat_futures.push_back(std::async(std::launch::async, [this, i, &pp]() {
                            solvers[i]->read_from_vector(pp.clauses, pp.varCount);
                            return solvers[i]->solve();
                        }));
                    }
                    
                    for (int i = nbPrsYalsat; i < nbPrsYalsat + nbSbvaYalsat; i++) {
                        yalsat_futures.push_back(std::async(std::launch::async, [this, i, &pp]() {
                            yalsat_solvers[i]->read_from_vector(pp.clauses, pp.varCount);
                            return yalsat_solvers[i]->solve();
                        }));
                    }
                }
            }
        }
        
        if (sbva_completed && !any_success) {
            for (int i = nbPrsKissat; i < nbPrsKissat + nbSbvaKissat && !any_success; i++) {
                int idx = i;
                if (idx < kissat_futures.size() && kissat_futures[idx].valid()) {
                    auto status = kissat_futures[idx].wait_for(std::chrono::milliseconds(100));
                    if (status == std::future_status::ready) {
                        res = kissat_futures[idx].get();
                        if (res != 0) {
                            completed_thread = i;
                            any_success = true;
                            
                            if (res == 10) {
                                model.clear();
                                for (int j = 1; j <= pre->vars; j++) {
                                    model.push(solvers[i]->getValue(j));
                                }
                            }
                            break;
                        }
                    }
                }
            }
            
            // 检查SBVA-Yalsat求解器结果
            for (int i = nbPrsYalsat; i < nbPrsYalsat + nbSbvaYalsat && !any_success; i++) {
                // SBVA-Yalsat在yalsat_futures中的索引
                int idx = i;
                if (idx < yalsat_futures.size() && yalsat_futures[idx].valid()) {
                    auto status = yalsat_futures[idx].wait_for(std::chrono::milliseconds(100));
                    if (status == std::future_status::ready) {
                        res = yalsat_futures[idx].get();
                        if (res != 0) {
                            any_success = true;
                            
                            if (res == 10) {
                                model.clear();
                                for (int j = 1; j <= pre->vars; j++) {
                                    model.push(yalsat_solvers[i]->getValue(j));
                                }
                            }
                            break;
                        }
                    }
                }
            }
        }
        
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }

    
    for (int i = 0; i < nbKissat; i++) {
        if (solvers.size() > i && solvers[i] != nullptr) {
            solvers[i]->terminate();
        }
    }

    
    for (int i = 0; i < nbYalsat; i++) {
        if (yalsat_solvers.size() > i && yalsat_solvers[i] != nullptr) {
            yalsat_solvers[i]->terminate();
        }
    }
    
    for (auto& future : kissat_futures) {
        if (future.valid()) {
            try {
                future.wait_for(std::chrono::seconds(1));
            } catch (...) {
            }
        }
    }

    
    for (auto& future : yalsat_futures) {
        if (future.valid()) {
            try {
                future.wait_for(std::chrono::seconds(1));
            } catch (...) {
            }
        }
    }


    if (sbva_future.valid()) {  
        sbva_future.wait();
    }

    if (res == 10) {
        for (int i = 1; i <= pre->orivars; i++)
            if (pre->mapto[i]) pre->mapval[i] = (model[abs(pre->mapto[i])-1] > 0 ? 1 : -1) * (pre->mapto[i] > 0 ? 1 : -1);
        
        pre->get_complete_model();
        model.clear();
        for (int i = 1; i <= pre->orivars; i++) {
            model.push(i * pre->mapval[i]);
        }
    }

    return res;
}
