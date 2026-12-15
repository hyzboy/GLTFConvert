#include "GLTFConvertCore.h"
#include "pure/ClusterLod.h"
#include <iostream>
#include <sstream>
#include <string>
#include <vector>

#ifdef _DEBUG
#include <crtdbg.h>
#include <stdlib.h>
#endif

static void PrintUsage()
{
    std::cout << "Usage: GLTFConvert [options] <input.gltf|.glb> [output_dir]\n\n"
              << "Options:\n"
              << "  --no-images                 Skip exporting/converting textures\n"
              << "  --images-only               Only export textures, skip geometry/scenes\n"
              << "  --stats-json                Write <base>.stats.json conversion statistics\n"
              << "  --normal-v2un8 (default)    Export normals as 2-component UNorm8 octahedral format\n"
              << "  --normal-v2hf               Export normals as 2-component half-float\n"
              << "  --normal-v3f                Export normals as 3-component float3\n"
              << "  --with-tangent              Compute and export vertex tangents\n"
              << "  --with-skin                 Export skinning stream as separate .geometry chunks\n"
              << "  --with-morph                Export morph targets as separate .geometry chunks\n"
              << "  --with-skeleton             Export standalone .skeleton file\n"
              << "  --with-anim                 Export standalone .anim animation clips\n"
              << "  --pack-orm                  Auto-pack separate occlusion + metallicRoughness into ORM\n"
              << "  --collision=MODE            Export standalone .collision: none|trimesh|convex|vhacd (default none)\n"
              << "  --shadow-proxy              Export position-only simplified .shadow.geometry\n"
              << "  --discrete-lod[=N]          Export traditional discrete LODs .lodN.geometry (default 3)\n"
              << "  --meshlet (default)         Generate Meshlets for GPU-driven rendering\n"
              << "  --no-meshlet                Disable generating Meshlets\n"
              << "  --cluster-lod               Build hierarchical Cluster LOD DAG (requires --meshlet)\n"
              << "  --no-cluster-lod            Disable Cluster LOD (default)\n"
              << "  --lod-max-depth=N           Max group depth: 0 (default) = leaf only, N >= 1 = depth cap, auto = unlimited\n"
              << "  --lod-reduction=R           Per-group simplify ratio, 0 < R < 0.8 (default 0.5)\n"
              << "  --lod-error=E               Local-space absolute cut error (> 0); 'auto' = explicit automatic\n"
              << "                              mode that keeps every level and applies no quality budget\n"
              << "                              (required when --lod-max-depth builds coarser levels)\n"
              << "  --lod-group-size=N          Clusters per LOD group, 1..1024 (default 32)\n"
              << "  --lod-target-triangles=N    Target triangle count of the coarsest representation (0 = unset)\n"
              << "  --lod-min-triangles=N       Min triangles per cluster, 0 = builder default\n"
              << "  --lod-strict-target         Fail if the coarsest representation exceeds the target\n"
              << "  --lod-boundary-check=MODE   error (default) = fail when a coarse level drops a locked\n"
              << "                              boundary edge; warn = keep going and report bmiss=<n>\n"
              << "  --lod-boundary-lock=MODE    edges (default) = lock the endpoints of every boundary edge;\n"
              << "                              triangles = also lock the third corner of each triangle\n"
              << "                              using a locked edge (chain holds by construction, but the\n"
              << "                              whole boundary ring can no longer be simplified)\n"
              << "  --dgf                       Bake clusters to AMD DGF (1 Cluster = 1 x 128B block, Geometry v5)\n"
              << "  --no-dgf                    Disable DGF baking (default; export Standard clusters)\n"
              << "  --dgf-target-bits=N         DGF vertex quantization target bits, 10..16 (default 12)\n"
              << "  --config=<file.ini>         Specify GLTFConvert.ini configuration file path\n"
              << "  -h, --help                  Show this help message\n";
}

// 解析 "--name=value" 形式的数值选项。返回 false 表示该选项与 arg 不匹配；
// 匹配但值非法时置 bad=true（区间校验交给核心，CLI 只做语法解析）。
static bool MatchIntOption(const std::string &arg, const char *name, int &value, bool &bad)
{
    const std::string prefix = std::string(name) + "=";
    if (arg.rfind(prefix, 0) != 0) return false;
    std::istringstream is(arg.substr(prefix.size()));
    long long parsed = 0;
    is >> parsed;
    if (is.fail() || !is.eof()) { bad = true; return true; }
    value = static_cast<int>(parsed);
    return true;
}

static bool MatchFloatOption(const std::string &arg, const char *name, float &value, bool &bad)
{
    const std::string prefix = std::string(name) + "=";
    if (arg.rfind(prefix, 0) != 0) return false;
    std::istringstream is(arg.substr(prefix.size()));
    double parsed = 0.0;
    is >> parsed;
    if (is.fail() || !is.eof()) { bad = true; return true; }
    value = static_cast<float>(parsed);
    return true;
}

static int ReportBadOptionValue(const std::string &arg)
{
    std::cerr << "[Error] Invalid value for option: " << arg << "\n";
    PrintUsage();
    return 1;
}

static void OnProgress(float percentage, const char *stepName, void *user_data)
{
    (void)user_data;
    int pct = static_cast<int>(percentage * 100.0f);
    std::cout << "[Progress " << pct << "%] " << (stepName ? stepName : "") << std::endl;
}

int main(int argc, char *argv[])
{
#ifdef _DEBUG
    // Debug 构建：让 assert / CRT 错误报告写到 stderr 并直接终止，而不是弹模态对话框。
    // 否则批量转换（脚本、无人值守）会在对话框上永久阻塞且看不到任何输出。
    _CrtSetReportMode(_CRT_WARN, _CRTDBG_MODE_FILE);
    _CrtSetReportFile(_CRT_WARN, _CRTDBG_FILE_STDERR);
    _CrtSetReportMode(_CRT_ERROR, _CRTDBG_MODE_FILE);
    _CrtSetReportFile(_CRT_ERROR, _CRTDBG_FILE_STDERR);
    _CrtSetReportMode(_CRT_ASSERT, _CRTDBG_MODE_FILE);
    _CrtSetReportFile(_CRT_ASSERT, _CRTDBG_FILE_STDERR);
    _set_abort_behavior(0, _WRITE_ABORT_MSG);
#endif

    bool texconvAvailable = false;
    char texconvPath[1024] = {0};
    GLTFConvert_GetTexConvInfo(&texconvAvailable, texconvPath, sizeof(texconvPath));
    if (texconvAvailable)
        std::cout << "[Init] TexConv available: " << texconvPath << std::endl;
    else
        std::cout << "[Init] TexConv not found (continuing without textures conversion)" << std::endl;

    if (argc < 2)
    {
        PrintUsage();
        return 1;
    }

    GLTFConvertOptions options;
    GLTFConvert_InitDefaultOptions(&options);
    options.progress_cb = OnProgress;

    std::string configFilePath;
    std::string inputPath;
    std::string outDir;

    // Flags and positional arguments may be interleaved:
    // first non-flag is the input path, second is the optional output dir.
    int positionalsSeen = 0;
    for (int argIndex = 1; argIndex < argc; ++argIndex)
    {
        std::string a = argv[argIndex];
        if (a == "-h" || a == "--help")
        {
            PrintUsage();
            return 0;
        }
        if (a == "--no-images") { options.export_images = false; continue; }
        if (a == "--images-only") { options.images_only = true; continue; }
        if (a == "--stats-json") { options.stats_json = true; continue; }
        if (a == "--normal-v2un8" || a == "--normal-format=v2un8") { options.normal_format = GLTF_NORMAL_V2UN8; continue; }
        if (a == "--normal-v2hf" || a == "--normal-format=v2hf") { options.normal_format = GLTF_NORMAL_V2HF; continue; }
        if (a == "--normal-v3f" || a == "--normal-format=v3f") { options.normal_format = GLTF_NORMAL_V3F; continue; }
        if (a == "--with-tangent") { options.export_tangent = true; continue; }
        if (a == "--shadow-proxy") { options.shadow_proxy = true; continue; }
        if (a == "--with-skin") { options.with_skin = true; continue; }
        if (a == "--with-morph") { options.with_morph = true; continue; }
        if (a == "--with-skeleton") { options.with_skeleton = true; continue; }
        if (a == "--with-anim") { options.with_anim = true; continue; }
        if (a == "--pack-orm") { options.pack_orm = true; continue; }
        if (a.rfind("--collision=", 0) == 0)
        {
            const std::string m = a.substr(12);
            if (m == "none") options.collision_mode = 0;
            else if (m == "trimesh") options.collision_mode = 1;
            else if (m == "convex") options.collision_mode = 2;
            else if (m == "vhacd") options.collision_mode = 3;
            else
            {
                std::cerr << "[Error] Invalid value for option: " << a << " (expected none|trimesh|convex|vhacd)\n";
                return 1;
            }
            continue;
        }
        if (a == "--discrete-lod") { options.discrete_lod = true; continue; }
        if (a.rfind("--discrete-lod=", 0) == 0)
        {
            std::istringstream is(a.substr(15));
            int levels = 0;
            if (!(is >> levels) || !is.eof() || levels < 1 || levels > 8)
            {
                std::cerr << "[Error] Invalid value for option: " << a << " (expected 1..8)\n";
                return 1;
            }
            options.discrete_lod = true;
            options.discrete_lod_levels = levels;
            continue;
        }
        if (a == "--meshlet" || a == "--enable-meshlet") { options.build_meshlets = true; continue; }
        if (a == "--no-meshlet" || a == "--disable-meshlet") { options.build_meshlets = false; continue; }
        if (a == "--cluster-lod" || a == "--enable-cluster-lod") { options.cluster_lod = true; continue; }
        if (a == "--no-cluster-lod" || a == "--disable-cluster-lod") { options.cluster_lod = false; continue; }
        if (a == "--dgf" || a == "--enable-dgf") { options.dgf_enabled = true; continue; }
        if (a == "--no-dgf" || a == "--disable-dgf") { options.dgf_enabled = false; continue; }
        if (a == "--lod-strict-target") { options.lod_strict_target = true; continue; }
        if (a == "--lod-boundary-check=error") { options.lod_boundary_check_strict = true; continue; }
        if (a == "--lod-boundary-check=warn") { options.lod_boundary_check_strict = false; continue; }
        if (a.rfind("--lod-boundary-check=", 0) == 0)
        {
            std::cerr << "[Error] Invalid option: " << a
                      << " (expected --lod-boundary-check=error|warn)\n";
            PrintUsage();
            return 1;
        }
        if (a == "--lod-boundary-lock=triangles") { options.lod_boundary_lock_triangles = true; continue; }
        if (a == "--lod-boundary-lock=edges") { options.lod_boundary_lock_triangles = false; continue; }
        if (a.rfind("--lod-boundary-lock=", 0) == 0)
        {
            std::cerr << "[Error] Invalid option: " << a
                      << " (expected --lod-boundary-lock=triangles|edges)\n";
            PrintUsage();
            return 1;
        }
        bool badValue = false;
        if (a == "--lod-max-depth=auto")
        { options.lod_max_depth = pure::kLodDepthUnlimited; continue; }
        if (MatchIntOption(a, "--lod-max-depth", options.lod_max_depth, badValue))
        { if (badValue) return ReportBadOptionValue(a); continue; }
        if (MatchIntOption(a, "--lod-group-size", options.lod_group_size, badValue))
        { if (badValue) return ReportBadOptionValue(a); continue; }
        if (MatchIntOption(a, "--lod-target-triangles", options.lod_target_triangles, badValue))
        { if (badValue) return ReportBadOptionValue(a); continue; }
        if (MatchIntOption(a, "--lod-min-triangles", options.lod_min_triangles, badValue))
        { if (badValue) return ReportBadOptionValue(a); continue; }
        if (MatchFloatOption(a, "--lod-reduction", options.lod_reduction, badValue))
        { if (badValue) return ReportBadOptionValue(a); continue; }
        if (MatchIntOption(a, "--dgf-target-bits", options.dgf_target_bits, badValue))
        { if (badValue) return ReportBadOptionValue(a); continue; }
        if (a == "--lod-error=auto")
        { options.lod_error = pure::kLodErrorAuto; continue; }
        if (MatchFloatOption(a, "--lod-error", options.lod_error, badValue))
        { if (badValue) return ReportBadOptionValue(a); continue; }
        if (a.rfind("--config=", 0) == 0)
        {
            configFilePath = a.substr(9);
            options.config_file = configFilePath.c_str();
            continue;
        }
        if (a.rfind("-", 0) == 0)
        {
            std::cerr << "[Error] Unknown option: " << a << "\n";
            PrintUsage();
            return 1;
        }
        if (positionalsSeen == 0)
        {
            inputPath = a;
            options.input_path = inputPath.c_str();
        }
        else if (positionalsSeen == 1)
        {
            outDir = a;
            options.output_dir = outDir.c_str();
        }
        else
        {
            std::cerr << "[Error] Too many positional arguments\n";
            PrintUsage();
            return 1;
        }
        ++positionalsSeen;
    }

    if (positionalsSeen < 1)
    {
        PrintUsage();
        return 1;
    }

    char errBuf[1024] = {0};
    if (!GLTFConvert_Process(&options, errBuf, sizeof(errBuf)))
    {
        std::cerr << "[Error] Conversion failed: " << errBuf << "\n";
        return 1;
    }

    return 0;
}
