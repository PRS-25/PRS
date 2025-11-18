#include "prs.hpp"
#include "../preprocess/preprocess.hpp"
#include "parellel_pre.hpp"

// 构造函数
PRS::PRS() {
    
}

// 析构函数
PRS::~PRS() {
    
}

// 配置求解器参数
void PRS::configure_solvers() {

    int num_solvers = solvers.size();

    int num_sat_group = 0;
    int num_unsat_group = 0;
    int num_default_group = 0;

    for (int i = 0; i < num_solvers; i++) {
        solvers[i]->configure("seed", rand());
        solvers[i]->configure("threads", num_solvers);
        solvers[i]->configure("quiet", 1);
        solvers[i]->configure("check", 0);
        solvers[i]->configure("factor", 0);
        if (OPT(regular_shifting)) solvers[i]->configure("order_reset", i);
        solvers[i]->configure("phase", i % 2);
    }

    for (int i = 0; i < num_solvers; i++) {
        solvers[i]->configure("sweep", 1);
        int group_rand = rand() % 3;
        if (group_rand == 0) {
            solvers[i]->setDiversifyGroup(10);
            solvers[i]->configure("target", 2);
            solvers[i]->configure("restartint", 50 + rand() % 100);
            solvers[i]->configure("restartmargin", rand() % 25 + 10);
            solvers[i]->configure("walkinitially", 1);
            solvers[i]->configure("walkrounds", rand() % (1 << 4));
            solvers[i]->configure("tier1", 2);
            solvers[i]->configure("tier2", 3);
        } else if (group_rand == 1) {
            solvers[i]->setDiversifyGroup(20);
            solvers[i]->configure("stable", 0);
            solvers[i]->configure("restartmargin", 10 + (rand() % 5));
        }
        else {
            solvers[i]->setDiversifyGroup(0);
        }
        if (i < num_solvers / 3) solvers[i]->configure("preprocess", 0);
    } 
}

// 导出回调函数
void PRS::export_callback(const int id, std::vector<std::shared_ptr<Clause>>& clauses) {
    // 获取当前时间
    auto current_time = std::chrono::steady_clock::now();
    
    // 检查是否达到分享时间间隔
    if (last_share_times[id].time_since_epoch().count() == 0 || 
        std::chrono::duration_cast<std::chrono::milliseconds>(
            current_time - last_share_times[id]).count() >= OPT(share_intv)) {
        
        // 更新最后分享时间
        last_share_times[id] = current_time;

        // 共享子句并根据填充率调整导出限制
        
        Bucket& bucket = buckets[id];

        // 将子句添加到桶中
        while (!clauses.empty()) {
            auto clause = clauses.back();
            clauses.pop_back();
            bucket.addClause(clause);
        }

        // 收集要分享的子句
        std::vector<std::shared_ptr<Clause>> share_buffer = bucket.collectSharingClauses();

        // 向其他求解器分享子句
        for (int i = 0; i < solvers.size(); i++) {
            if (i != id) {
                for (auto& clause : share_buffer) {
                    solvers[i]->importClause(clause);
                }
            }
        }

        // 更新桶的填充率
        int percent = bucket.getSharePercent();
        // 负反馈调节
        if (percent < 75) solvers[id]->broadenExportLimit();
        if (percent > 98) solvers[id]->restrictExportLimit();
        bucket.clear();
    }
}

// 获取求解结果模型
vec<int>& PRS::getModel() {
    return model;
} 