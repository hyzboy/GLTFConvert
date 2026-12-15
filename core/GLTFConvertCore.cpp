#include "GLTFConvertCore.h"

#include <iostream>
#include <filesystem>
#include <string>
#include <cstring>
#include <cmath>
#include <sstream>
#include <algorithm>

#include "gltf/import/GLTFImporter.h"
#include "gltf/GLTFModel.h"
#include "gltf/ConvertSettings.h"
#include "lod/ClusterLodBuild.h"
#include "pure/Model.h"
#include "TexConv.h"
#include "export/ModelExportData.h"

namespace gltf
{
    struct ConvertSettings;
    bool ConvertFromGLTF(const GLTFModel &src, pure::Model &dst, const ConvertSettings &settings,
                         std::vector<std::string> &build_reports, std::string &error);
}

namespace exporters
{
    bool ExportPureModel(pure::Model &sm, const std::filesystem::path &outDir, bool exportImagesFlag, bool imagesOnly,
                         const ExportOptions &exportOptions);
}

static void EmitLog(const GLTFConvertOptions *opt, GLTFLogLevel level, const std::string &msg)
{
    if (opt && opt->log_cb)
    {
        opt->log_cb(level, msg.c_str(), opt->user_data);
    }
    else
    {
        if (level == GLTF_LOG_ERROR)
            std::cerr << "[GLTFConvert Error] " << msg << std::endl;
        else if (level == GLTF_LOG_WARN)
            std::cout << "[GLTFConvert Warn] " << msg << std::endl;
        else
            std::cout << "[GLTFConvert] " << msg << std::endl;
    }
}

static void EmitProgress(const GLTFConvertOptions *opt, float percentage, const char *stepName)
{
    if (opt && opt->progress_cb)
    {
        opt->progress_cb(percentage, stepName, opt->user_data);
    }
}

static void SetError(char *err_buf, size_t err_buf_len, const std::string &err)
{
    if (err_buf && err_buf_len > 0)
    {
        strncpy(err_buf, err.c_str(), err_buf_len - 1);
        err_buf[err_buf_len - 1] = '\0';
    }
}

extern "C"
{

void GLTFConvert_InitDefaultOptions(GLTFConvertOptions *options)
{
    if (!options) return;
    std::memset(options, 0, sizeof(*options));
    options->export_images    = true;
    options->images_only      = false;
    options->stats_json       = false;
    options->shadow_proxy     = false;
    options->discrete_lod     = false;
    options->discrete_lod_levels = 3;
    options->collision_mode   = 0;
    options->with_skin        = false;
    options->with_morph       = false;
    options->with_skeleton    = false;
    options->with_anim        = false;
    options->pack_orm         = false;
    options->normal_format    = GLTF_NORMAL_V2UN8;
    options->export_tangent   = false;
    options->build_meshlets   = true;

    options->cluster_lod          = false;
    options->lod_max_depth        = pure::kLodDepthLeafOnly;
    options->lod_reduction        = 0.5f;
    options->lod_error            = pure::kLodErrorUnset;
    options->lod_group_size       = 32;
    options->lod_target_triangles = 0;
    options->lod_min_triangles    = 0;
    options->lod_strict_target    = false;
    options->lod_boundary_check_strict = true;
    options->lod_boundary_lock_triangles = false;

    options->dgf_enabled     = false;
    options->dgf_target_bits = 12;
}

// Cluster LOD 参数集中校验：越界一律报错，不做静默夹紧。
static bool ValidateClusterLodOptions(const GLTFConvertOptions &options, std::string &err)
{
    if (options.lod_max_depth < pure::kLodDepthUnlimited)
    {
        err = "lod_max_depth must be -1 (unlimited), 0 (leaf only) or >= 1";
        return false;
    }
    if (options.lod_group_size < 1 || options.lod_group_size > 1024)
    {
        err = "lod_group_size must be in [1, 1024]";
        return false;
    }
    // 上限 0.8：meshoptimizer 的「停滞」判定门限是 0.85，lod_reduction 太接近 1 会让每组在 depth-0 就被判停滞，
    // 生成不出更粗的层级（DAG 退化为单层），因此这里直接拒绝而不是静默降级。
    if (!(options.lod_reduction > 0.0f) || !(options.lod_reduction < 0.8f))
    {
        err = "lod_reduction must be in (0, 0.8): values >= 0.8 leave no headroom over the 0.85 stuck threshold, so no coarser LOD levels are generated";
        return false;
    }
    if (options.lod_target_triangles < 0 || options.lod_min_triangles < 0)
    {
        err = "lod_target_triangles / lod_min_triangles must be >= 0 (0 = unset)";
        return false;
    }
    if (options.lod_min_triangles >= 124)
    {
        err = "lod_min_triangles must be < 124 (meshlet triangle cap)";
        return false;
    }
    if (options.dgf_target_bits < 10 || options.dgf_target_bits > 16)
    {
        err = "dgf_target_bits must be in [10, 16]";
        return false;
    }
    if (options.dgf_enabled && !options.build_meshlets)
    {
        err = "dgf requires meshlet generation (--dgf conflicts with --no-meshlet)";
        return false;
    }
    if (!options.cluster_lod)
    {
        return true; // 关闭 LOD 时其余字段仅做区间检查
    }
    if (!options.build_meshlets)
    {
        err = "cluster_lod requires meshlet generation (--cluster-lod conflicts with --no-meshlet)";
        return false;
    }
    // lod_error 三态：> 0 = 显式误差预算；-2 = 显式"自动"（保留完整 DAG，不做离线裁剪，不构成质量预算）；
    // -1 = 未设置。启用粗层（max_depth != 0）时必须显式选择其中一种，不接受"默认自动"。
    if (options.lod_max_depth != pure::kLodDepthLeafOnly)
    {
        if (!(options.lod_error > 0.0f) && options.lod_error != pure::kLodErrorAuto)
        {
            err = options.lod_error == pure::kLodErrorUnset
                ? "lod_error must be set when building coarser levels: pass a positive error budget or --lod-error=auto"
                : "lod_error must be a positive finite value, or the explicit automatic mode (--lod-error=auto)";
            return false;
        }
    }
    if (options.lod_error > 0.0f && !std::isfinite(options.lod_error))
    {
        err = "lod_error must be finite";
        return false;
    }
    if (options.lod_error != pure::kLodErrorAuto && options.lod_error != pure::kLodErrorUnset && !(options.lod_error > 0.0f))
    {
        err = "lod_error must be > 0, or -2 (explicit automatic mode); 0 and other negative values are not accepted";
        return false;
    }
    if (options.lod_target_triangles > 0 && options.lod_min_triangles > options.lod_target_triangles)
    {
        err = "lod_min_triangles must not exceed lod_target_triangles";
        return false;
    }
    return true;
}

bool GLTFConvert_GetTexConvInfo(bool *out_available, char *out_path, size_t max_path_len)
{
    std::filesystem::path texPath;
    bool avail = texconv::Initialize(&texPath);
    if (out_available)
        *out_available = avail;

    if (out_path && max_path_len > 0)
    {
        std::string s = texPath.string();
        strncpy(out_path, s.c_str(), max_path_len - 1);
        out_path[max_path_len - 1] = '\0';
    }
    return avail;
}

bool GLTFConvert_Process(const GLTFConvertOptions *options, char *err_buf, size_t err_buf_len)
{
    if (err_buf && err_buf_len > 0)
        err_buf[0] = '\0';

    if (!options)
    {
        SetError(err_buf, err_buf_len, "options pointer is null");
        return false;
    }

    if (!options->input_path || options->input_path[0] == '\0')
    {
        std::string err = "Input file path is empty";
        EmitLog(options, GLTF_LOG_ERROR, err);
        SetError(err_buf, err_buf_len, err);
        return false;
    }

    std::filesystem::path inputPath(options->input_path);
    if (!std::filesystem::exists(inputPath))
    {
        std::string err = "Input file does not exist: " + inputPath.string();
        EmitLog(options, GLTF_LOG_ERROR, err);
        SetError(err_buf, err_buf_len, err);
        return false;
    }

    std::string option_error;
    if (!ValidateClusterLodOptions(*options, option_error))
    {
        EmitLog(options, GLTF_LOG_ERROR, option_error);
        SetError(err_buf, err_buf_len, option_error);
        return false;
    }

    std::filesystem::path outDir;
    if (options->output_dir && options->output_dir[0] != '\0')
        outDir = options->output_dir;

    if (options->config_file && options->config_file[0] != '\0')
    {
        texconv::SetCustomConfigFile(options->config_file);
    }

    EmitProgress(options, 0.0f, "Init");

    std::filesystem::path texconvPath;
    if (texconv::Initialize(&texconvPath))
    {
        EmitLog(options, GLTF_LOG_INFO, "TexConv available: " + texconvPath.string());
    }
    else
    {
        EmitLog(options, GLTF_LOG_WARN, "TexConv not found (texture compression might be skipped or limited)");
    }

    bool exportImages = options->export_images;
    bool imagesOnly   = options->images_only;
    if (imagesOnly && !exportImages)
    {
        EmitLog(options, GLTF_LOG_WARN, "images_only is set, overriding export_images to true");
        exportImages = true;
    }

    pure::ClusterLodParams lodParams;
    lodParams.enabled = options->cluster_lod;
    lodParams.max_depth = options->lod_max_depth;
    lodParams.reduction = options->lod_reduction;
    lodParams.error = options->lod_error;
    lodParams.group_size = options->lod_group_size;
    lodParams.target_triangles = options->lod_target_triangles;
    lodParams.min_triangles = options->lod_min_triangles;
    lodParams.strict_target = options->lod_strict_target;
    lodParams.boundary_check_strict = options->lod_boundary_check_strict;
    lodParams.boundary_lock_triangles = options->lod_boundary_lock_triangles;
    lodParams.dgf_mode = options->dgf_enabled;

    gltf::ConvertSettings convertSettings;
    convertSettings.normal_format = static_cast<pure::NormalExportFormat>(options->normal_format);
    convertSettings.export_tangent = options->export_tangent;
    convertSettings.build_meshlets = options->build_meshlets;
    convertSettings.with_skin = options->with_skin;
    convertSettings.with_morph = options->with_morph;
    convertSettings.with_skeleton = options->with_skeleton;
    convertSettings.with_anim = options->with_anim;
    convertSettings.cluster_lod = lodParams;

    EmitProgress(options, 0.15f, "Parsing glTF");
    EmitLog(options, GLTF_LOG_INFO, "Loading model: " + inputPath.string());

    GLTFModel model;
    const char *import_error = nullptr;
    if (!gltf::ImportFastGLTF(inputPath, model, import_error))
    {
        if (import_error)
        {
            EmitLog(options, GLTF_LOG_ERROR, import_error);
            SetError(err_buf, err_buf_len, import_error);
            return false;
        }
        std::string err = "Failed to import glTF model from " + inputPath.string();
        EmitLog(options, GLTF_LOG_ERROR, err);
        SetError(err_buf, err_buf_len, err);
        return false;
    }

    EmitProgress(options, 0.45f, "Converting geometry");
    EmitLog(options, GLTF_LOG_INFO, "Converting glTF model to engine format...");
    pure::Model sm;
    std::vector<std::string> build_reports;
    std::string conversion_error;
    if (!gltf::ConvertFromGLTF(model, sm, convertSettings, build_reports, conversion_error))
    {
        EmitLog(options, GLTF_LOG_ERROR, conversion_error);
        SetError(err_buf, err_buf_len, conversion_error);
        return false;
    }

    // Cluster DAG 构建摘要（未启用 Meshlet LOD 时列表为空）
    for (const std::string &report : build_reports)
        EmitLog(options, GLTF_LOG_INFO, report);

    exporters::ExportOptions export_options;
    {
        exporters::ModelImportInfo &import_info = export_options.import_info;
        import_info.source = options->input_path;
        std::replace(import_info.source.begin(), import_info.source.end(), '\\', '/');
        std::error_code abs_ec;
        const std::filesystem::path abs_input = std::filesystem::absolute(inputPath, abs_ec);
        if (!abs_ec)
        {
            import_info.source_absolute = abs_input.generic_string();
        }
        switch (options->normal_format)
        {
        case GLTF_NORMAL_V2HF: import_info.normal_format = "V2HF"; break;
        case GLTF_NORMAL_V3F:  import_info.normal_format = "V3F"; break;
        default:               import_info.normal_format = "V2UN8"; break;
        }
        import_info.export_images = options->export_images;
        import_info.export_tangent = options->export_tangent;
        import_info.build_meshlets = options->build_meshlets;
        import_info.cluster_lod = options->cluster_lod;
        import_info.lod_max_depth = options->lod_max_depth;
        import_info.lod_reduction = options->lod_reduction;
        import_info.lod_error = options->lod_error;
        import_info.lod_group_size = options->lod_group_size;
        import_info.lod_target_triangles = options->lod_target_triangles;
        import_info.lod_min_triangles = options->lod_min_triangles;
        import_info.lod_strict_target = options->lod_strict_target;
        import_info.lod_boundary_check_strict = options->lod_boundary_check_strict;
        import_info.lod_boundary_lock_triangles = options->lod_boundary_lock_triangles;
        import_info.dgf_enabled = options->dgf_enabled;
        import_info.dgf_target_bits = options->dgf_target_bits;
    }
    export_options.geometry.dgf_enabled = options->dgf_enabled;
    export_options.geometry.dgf_target_bits = options->dgf_target_bits;
    export_options.write_stats_json = options->stats_json;
    export_options.shadow_proxy = options->shadow_proxy;
    export_options.discrete_lod = options->discrete_lod;
    export_options.discrete_lod_levels = options->discrete_lod_levels;
    export_options.collision_mode = options->collision_mode;
    export_options.with_skeleton = options->with_skeleton;
    export_options.with_anim = options->with_anim;
    export_options.pack_orm = options->pack_orm;

    EmitProgress(options, 0.70f, "Exporting pure model");
    EmitLog(options, GLTF_LOG_INFO, "Exporting and packing assets...");
    if (!exporters::ExportPureModel(sm, outDir, exportImages, imagesOnly, export_options))
    {
        std::string err = "Failed to export pure model to destination directory";
        EmitLog(options, GLTF_LOG_ERROR, err);
        SetError(err_buf, err_buf_len, err);
        return false;
    }

    EmitProgress(options, 1.0f, "Done");
    EmitLog(options, GLTF_LOG_INFO, "Export completed successfully: " + inputPath.string());
    return true;
}

} // extern "C"
