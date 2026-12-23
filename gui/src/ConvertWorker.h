#pragma once

#include <QObject>
#include <QString>
#include <QList>
#include <atomic>
#include "GLTFConvertCore.h"
#include "pure/ClusterLod.h"

struct TaskItem
{
    QString input_path;
    QString output_dir;
};

struct UIConvertOptions
{
    int normal_format = 0;      // 0: V2UN8, 1: V2HF, 2: V3F
    bool with_tangent = false;
    bool make_meshlet = true;
    bool export_images = true;
    bool images_only = false;
    QString custom_config_file;

    // 导出扩展（与 CLI 参数一一对应）
    bool stats_json = false;
    bool shadow_proxy = false;
    bool discrete_lod = false;
    int discrete_lod_levels = 3;
    int collision_mode = 0;     // 0=none 1=trimesh 2=convex 3=vhacd
    bool pack_orm = false;
    bool with_skin = false;
    bool with_morph = false;
    bool with_skeleton = false;
    bool with_anim = false;
    bool dgf_enabled = false;
    int dgf_target_bits = 12;

    // Cluster LOD（默认关闭）
    bool cluster_lod = false;
    int lod_max_depth = pure::kLodDepthLeafOnly;    // 0 = 仅叶；-1 = 不限；>=1 = 深度上限
    float lod_reduction = 0.5f;         // (0,0.8)
    float lod_error = pure::kLodErrorUnset;  // >0 = 误差预算；kLodErrorAuto = 显式自动（保留全部层，无质量预算）
    int lod_group_size = 32;            // 1..1024
    int lod_target_triangles = 0;       // 0 = 不设置
    int lod_min_triangles = 0;          // 0 = 构建器默认
    bool lod_strict_target = false;
    bool lod_boundary_check_strict = true;  // false = 边界链缺口只告警（--lod-boundary-check=warn）
    bool lod_boundary_lock_triangles = false; // true = 连三角形角点也锁（--lod-boundary-lock=triangles）
};

class ConvertWorker : public QObject
{
    Q_OBJECT

public:
    explicit ConvertWorker(QObject *parent = nullptr);
    ~ConvertWorker() override = default;

    void SetTasks(const QList<TaskItem> &tasks, const UIConvertOptions &options);
    void Cancel();

public Q_SLOTS:
    void Run();

Q_SIGNALS:
    void TaskStarted(int taskIndex, int totalTasks, const QString &filePath);
    void TaskProgress(int taskIndex, float percentage, const QString &stepName);
    void TaskLog(int level, const QString &message);
    void TaskFinished(int taskIndex, bool success);
    void AllFinished(int successCount, int failCount);

private:
    static void ProgressCallbackThunk(float percentage, const char *step_name, void *user_data);
    static void LogCallbackThunk(GLTFLogLevel level, const char *msg, void *user_data);

    void HandleProgress(float percentage, const QString &step_name);
    void HandleLog(int level, const QString &msg);

    QList<TaskItem> m_tasks;
    UIConvertOptions m_options;
    std::atomic<bool> m_cancelRequested{false};
    int m_currentTaskIndex = 0;
};
