# GLTFConvert 技术文档

## 概述

**GLTFConvert** 是 ULRE 引擎工具链中的 3D 资产转换器，负责将标准 `.gltf` / `.glb` 模型文件转换为引擎专用的 **Pure Model** 格式，并输出到 `.ModelAsset` 目录中。核心逻辑位于 C ABI 动态库 `GLTFConvertCore`，由命令行程序 `GLTFConvert` 与 Qt6 GUI（`GLTFConvertQt`，可选）共用。基于 C++20 标准构建，目标平台为 Windows/MSVC，同时支持 GCC/Clang。

---

## 构建系统

### CMake 配置

| 项目 | 值 |
|---|---|
| CMake 最低版本 | 3.16 |
| C++ 标准 | C++20 |
| 构建模式 | MSVC AVX2 + OpenMP(llvm)，支持 Release `/O2 /Oi /Ot` |
| CRT | 转换核心和 VHACD 插件使用动态 CRT（MSVC `/MD`）；桥接库与 CMCore 的 CRT 一致，双方仅交换借用的 C 数据 |

### 构建目标

```
GLTFConvert/
├── GLTFConvertCore (SHARED DLL) — Pure Model 数据模型 + 导入/转换/LOD/DGF/导出管线
│   └── PureModel (ALIAS)        — GLTFConvertCore 的别名目标
├── GLTFConvertCollisionBridge (SHARED) — CMCore 插件管理桥接库，隔离运行库
├── GLTFConvertCollisionVHACD (SHARED) — CMCore 的 Collision.VHACD 插件
├── GLTFConvert     (CLI)        — 命令行入口（cli/main.cpp）
├── GLTFConvertQt   (GUI, 可选)  — Qt6 Widgets 外壳（gui/，需 Qt6 >= 6.5）
├── GLTFConvertClusterLodTest    — Cluster DAG 手工用例单元测试（EXCLUDE_FROM_ALL）
├── GLTFConvertMeshletCheck      — check/verify_meshlets.py 校验目标
└── GLTFConvertTransformCheck    — check/verify_transform_chain.py 变换链校验目标
```

### 第三方依赖

| 依赖 | 用途 |
|---|---|
| `glm` | 向量/矩阵/四元数数学（Vulkan SDK 内提供） |
| `fastgltf` | GLTF/GLB 文件解析（vcpkg） |
| `nlohmann_json` | JSON 序列化/反序列化（vcpkg） |
| `Vulkan SDK` | VkFormat 枚举（顶点属性格式） |
| `MiniPack`（`minipack_writer`） | 二进制打包格式写入器（同仓 `src/Tools/MiniPack`） |
| `CMCore` / `CMCoreType` | 公共 API 导入导出标记、碰撞插件加载与接口协议 |
| `meshoptimizer` | Meshlet 构建、简化与 Cluster LOD（子模块） |
| `DGF-SDK`（`3rdpty/DGF-SDK`） | AMD DGF 块离线烘焙（DGFLib + DGFBaker） |
| `Qt6`（可选） | GUI 外壳（vcpkg `qtbase`） |
| `TexConv`（可选） | DirectX 纹理格式转换工具，运行期检测 |

---

## 目录结构与模块划分

```
GLTFConvert/
├── include/             — C ABI 公共头（GLTFConvertCore.h）
├── core/                — GLTFConvert_Process 实现与参数校验
├── cli/                 — 命令行入口（main.cpp）
├── gui/                 — Qt6 GUI 外壳（GLTFConvertQt）
├── gltf/                — GLTF 数据结构 + 入口
│   ├── ConvertSettings.h — 每次转换显式传递的设置（无全局可变状态）
│   ├── import/          — GLTF → GLTFModel 导入层
│   └── convert/         — GLTFModel → pure::Model 转换层
├── pure/                — 引擎 Pure Model 数据结构与文件 ABI
├── lod/                 — Meshlet Cluster LOD DAG 构建/校验/oracle
├── dgf/                 — AMD DGF 128B 块离线烘焙编解码
├── export/              — pure::Model → 文件导出管线
├── math/                — 边界体积、变换工具
├── common/              — 顶点属性、格式、索引类型等公共定义
├── check/               — 校验脚本与 Cluster DAG 单测
├── meshoptimizer/       — 第三方子模块
├── TexConv.h/.cpp       — TexConv 外部工具封装
└── CMakeLists.txt       — 构建配置
```

---

## 命令行用法

```
GLTFConvert [options] <input.gltf|.glb> [output_dir]
```

| 参数 | 说明 |
|---|---|
| `<input>` | 输入的 `.gltf` 或 `.glb` 文件路径 |
| `[output_dir]` | 输出目录（可选，默认与输入文件同目录） |
| `--no-images` | 跳过图像导出 |
| `--images-only` | 仅导出图像，跳过几何/材质/场景 |
| `--normal-v2un8` / `--normal-v2hf` / `--normal-v3f`（或 `--normal-format=...`） | 法线导出格式（默认 `v2un8` 八面体压缩） |
| `--with-tangent` | 计算并导出顶点切线（默认不导出） |
| `--stats-json` | 输出 `<base>.stats.json` 转换统计（顶点/三角/Cluster/包围盒等） |
| `--shadow-proxy` | 导出仅位置减面的 `<base>[.<idx>].shadow.geometry` 阴影代理 |
| `--discrete-lod[=N]` | 导出传统离散 LOD `<base>[.<idx>].lodN.geometry`（默认 3 级） |
| `--collision=none\|trimesh\|convex\|vhacd` | 导出独立 `<base>[.<idx>].collision`（MiniPack v2，含 `CollisionHulls` 每凸包区间），并在 `.model.toml` 记录 `[collision]` 引用。`convex`/`vhacd` 需要 CMCore 插件 `CMP.Collision.VHACD.dll`（Windows）或 `libCMP.Collision.VHACD.so`（Linux），可通过 `GLTFCONVERT_COLLISION_PLUGIN_DIR` 指定目录；加载或导出失败会中止转换。`UBX_`/`USP_`/`UCP_` 前缀节点自动提取为 `[[collision_primitives]]` 且不渲染 |
| `--with-skin` | 将 `JOINTS_0`/`WEIGHTS_0` 归一化为 `.geometry` 独立 MiniPack 块 `skin_meta`/`skin_joints`/`skin_weights` |
| `--with-morph` | 将 glTF morph targets 导出为 `.geometry` 独立块 `morph_meta`/`morph_target_*`（Y-up→Z-up） |
| `--with-skeleton` | 导出独立可复用 `.skeleton`（关节树、Bind Pose TRS、Z-up 逆绑定矩阵） |
| `--with-anim` | 导出独立 `.anim`（T/R/S 与 morph weights 轨道，Z-up） |
| `--pack-orm` | 当 occlusion 与 metallicRoughness 贴图分离时，用内置 stb_image 合成 `R=AO,G=Rough, B=Metal` 的 `<base>.ORM.<mat>.Tex2D` 并更新 recipe |
| `--meshlet` / `--no-meshlet` | 生成 / 不生成 Meshlet（Cluster LOD 的前置条件） |
| `--cluster-lod` / `--no-cluster-lod` | 构建分层 Cluster LOD DAG（默认关闭；关闭时 `.geometry` 输出与不启用 LOD 逐字节等价） |
| `--dgf` / `--no-dgf` | 开启 / 关闭 AMD DGF 离线烘焙（默认关闭）。开启时 1 Cluster = 1 个 128B DGF 块，Geometry v5 `cluster_header.flags` bit0=1；离线聚簇默认收紧到 16V/16T。烘焙若会使有效三角形退化或翻转，该几何自动回退为 Standard 并输出警告 |
| `--dgf-target-bits=N` | DGF 顶点量化目标位宽，10..16（默认 12） |
| `--lod-max-depth=N` | 分组深度上限。`0`（默认）= **仅叶**，不构建任何粗层；`N >= 1` = 允许的最大 group 深度；`auto` = 不限（由误差/目标自然收敛）。深度不是「必有 N 级」，不同区域可提前终止 |
| `--lod-reduction=R` | 每组保留三角形比例，`0 < R < 0.8`（默认 `0.5`）；`>= 0.8` 时简化器判定「停滞」，无法生成更粗层级 |
| `--lod-error=E` | 局部空间绝对 cut 误差预算，必须 `> 0`；离线丢弃超出预算的更粗组，小于首层跃变误差会使 DAG 退化为单层（`note=leafonly`）。`auto` = 显式自动模式：保留全部层级、不做离线裁剪，**不构成已验证的质量预算**。构建粗层（`--lod-max-depth != 0`）时必须显式给出 `E` 或 `auto`，不接受默认值 |
| `--lod-group-size=N` | 每个 LOD 组的 cluster 目标数，`1..1024`（默认 `32`） |
| `--lod-target-triangles=N` | 最粗表示的目标三角形数，`0` = 不设置 |
| `--lod-min-triangles=N` | 每个 cluster 的最小三角形数，`0` = 构建器默认 |
| `--lod-strict-target` | 最粗表示超出目标三角形数时判失败 |
| `--lod-boundary-check=error\|warn` | 边界链对拍失败时中止（默认 `error`）或仅告警继续 |
| `--lod-boundary-lock=edges\|triangles` | 边界锁强度：仅锁端点（默认）或连三角形第三角点一起锁 |
| `--config=<file.ini>` | 指定 `GLTFConvert.ini` 配置文件路径 |
| `-h` / `--help` | 显示用法 |

索引统一为 `uint32`（glTF 的 U8/U16 索引在导入时展开为 U32），不再提供索引位宽开关。
参数语义、文件/GPU ABI、校验规则与实测数据见 `doc/meshlet-lod-build-contract.md`。

---

## 核心数据结构

### GLTF 层（中间表示）

导入的原始 GLTF 数据以 `GLTFModel` 为根，仅作为中间数据，不参与导出。

```
GLTFModel
├── source              — 原始文件路径
├── primitives[]        — GLTFPrimitive（GLTFGeometry + 材质引用）
├── meshes[]            — GLTFMesh（primitive 索引列表）
├── nodes[]             — GLTFNode（变换 + 子节点 + mesh 引用）
├── scenes[]            — GLTFScene（根节点列表）
├── materials[]         — GLTFMaterial（PBR + 扩展）
├── images[]            — GLTFImage（原始数据或 URI）
├── textures[]          — GLTFTexture（image + sampler 映射）
└── samplers[]          — GLTFSampler（过滤/寻址模式）
```

#### GLTFGeometry

```cpp
struct GLTFGeometry {
    PrimitiveType           primitiveType;       // Triangles 等
    vector<GLTFGeometryAttribute> attributes;    // 顶点属性（含 accessorIndex）
    optional<vector<byte>>  indices;             // 原始索引数据
    optional<size_t>        indexCount;
    IndexType               indexType;           // 导入时统一为 U32（U8/U16 展开）
    optional<size_t>        indicesAccessorIndex;
};
```

#### GLTFMaterial（支持的 KHR 扩展）

| 扩展名 | 数据字段 |
|---|---|
| 核心 PBR | baseColorFactor, metallicFactor, roughnessFactor, textures |
| `KHR_materials_emissive_strength` | emissiveStrength |
| `KHR_materials_unlit` | （无数据，仅标记存在） |
| `KHR_materials_ior` | ior |
| `KHR_materials_transmission` | transmissionFactor, transmissionTexture |
| `KHR_materials_diffuse_transmission` | diffuseTransmissionFactor |
| `KHR_materials_specular` | specularFactor, specularColorFactor |
| `KHR_materials_clearcoat` | clearcoatFactor, roughness, normals |
| `KHR_materials_sheen` | sheenColorFactor, sheenRoughnessFactor |

---

### Pure Model 层（导出中间表示）

`pure::Model` 是最终导出前的引擎本地表示，由 `GLTFConvertCore` 动态库（别名目标 `PureModel`）定义。

```
pure::Model
├── model_source          — 来源文件路径
├── materials[]           — unique_ptr<Material>（多态，含 PBRMaterial 子类）
├── scenes[]              — Scene（name + 根节点索引列表）
├── nodes[]               — Node（name, transform, children, mesh, materials）
├── meshes[]              — Mesh（name, primitives 索引列表, bounding_volume）
├── geometry[]            — Geometry（唯一几何体，含顶点属性、包围体、索引）
├── primitives[]          — Primitive（geometry 索引 + material 索引）
├── images[]              — Image（name, mimeType, data, uri）
├── textures[]            — Texture（sampler + image 映射）
└── samplers[]            — Sampler（wrapS/T, magFilter, minFilter）
```

#### pure::Geometry

```cpp
struct Geometry {
    PrimitiveType                    primitiveType;
    vector<GeometryAttribute>        attributes;       // 顶点属性（VkFormat + 原始bytes）
    BoundingVolumes                  bounding_volume;  // AABB + OBB + Sphere
    optional<vector<byte>>           indicesData;      // 原始索引缓冲
    optional<GeometryIndicesMeta>    indices;          // 索引元数据（count + type）
    optional<vector<glm::vec3>>      positions;        // 解码后的位置数据（用于计算包围体）
    optional<int32_t>                material;
};
```

#### pure::PBRMaterial（继承 Material）

```cpp
struct PBRMaterial : Material {
    PBRMetallicRoughness pbr;           // baseColor/metallic/roughness + textures
    optional<TextureRef> normalTexture;
    optional<TextureRef> occlusionTexture;
    optional<TextureRef> emissiveTexture;
    float                emissiveFactor[3];
    AlphaMode            alphaMode;     // Opaque / Mask / Blend
    float                alphaCutoff;
    bool                 doubleSided;
    // 资源引用索引（用于导出时重映射）
    vector<size_t>       usedTextures;
    vector<size_t>       usedImages;
    vector<size_t>       usedSamplers;
};
```

---

### 公共类型（`common/`）

| 类型 | 说明 |
|---|---|
| `GeometryAttribute` | 顶点属性：name / count / VkFormat / raw data |
| `IndexType` | `U8` / `U16` / `U32` / `AUTO` / `ERR` |
| `PrimitiveType` | 图元类型（Triangles 等） |
| `VkFormat` | Vulkan 顶点 format 枚举（如 VK_FORMAT_R32G32B32_SFLOAT） |
| `VertexAttrib` | 向量基类型 + 分量数编码（历史兼容，新代码用 VkFormat） |

---

### 数学工具（`math/`）

| 结构 | 说明 |
|---|---|
| `AABB` | 轴对齐包围盒（float，min/max） |
| `OBB` | 朝向包围盒（center + axisX/Y/Z + halfSize） |
| `BoundingSphere` | 包围球（center + radius） |
| `BoundingVolumes` | 三合一：AABB + OBB + Sphere，支持 `fromPoints()` |
| `TRS` | 变换三元组（translation/rotation/scale），可转 `glm::mat4` |
| `NodeTransform` | 节点变换（矩阵或 TRS 形式） |
| `PackedBounds` | 用于二进制序列化的紧凑包围体 |

---

## 处理流程

```
┌────────────────────────┐
│  读取 .gltf / .glb     │  fastgltf::Parser
└──────────┬─────────────┘
           ▼
┌────────────────────────┐
│  导入到 GLTFModel      │  gltf::ImportFastGLTF()
│  - Materials           │    fastgltf::Options:
│  - Primitives          │      LoadExternalBuffers
│  - Meshes / Nodes      │      LoadGLBBuffers
│  - Scenes              │      DecomposeNodeMatrices
│  - Images/Textures     │      GenerateMeshIndices
│  - Samplers            │
└──────────┬─────────────┘
           ▼
┌────────────────────────┐
│  坐标系转换            │  Y-up → Z-up
│  - 节点本地变换旋转    │  RotateNodeLocalTransformsYUpToZUp()
│  - Primitive 顶点旋转  │  RotatePrimitivesYUpToZUp()
└──────────┬─────────────┘
           ▼
┌────────────────────────┐
│  转换到 pure::Model    │  gltf::ConvertFromGLTF()
│  - CopyImages          │
│  - CopyTextures        │
│  - CopySamplers        │
│  - CopyMaterials       │  GLTFMaterial → PBRMaterial
│  - CopyScenes/Nodes    │
│  - BuildUniqueGeometry │  相同几何体去重映射
│  - BuildPrimitives     │
│  - BuildMeshes         │
│  - ComputeMeshBounds   │  从 position 属性计算 AABB/OBB/Sphere
└──────────┬─────────────┘
           ▼
┌────────────────────────┐
│  导出文件              │  ExportPureModel()
│  - ExportNativeMaterials│  → .recipe.toml / .material_data.toml
│  - ExportGeometries    │  → .geometry 二进制
│  - ExportMeshes        │  → .mesh JSON
│  - ExportImages        │  → 图像文件（复制或 TexConv 转换）
│  - BuildModelExportData│  构建场景导出数据
│  - WriteModelToml      │  → .model.toml 作者态
└────────────────────────┘
```

---

## 输出格式

所有文件输出到 `<output_dir>/<baseName>.ModelAsset/` 目录下。

### 文件命名规则

| 文件类型 | 命名格式 | 示例 |
|---|---|---|
| 几何体 | `<baseName>.<index>.geometry` | `Sword.0.geometry` |
| 材质配方 | `GLTF.<baseName>.<matName>.recipe.toml` | `GLTF.Sword.Metal.recipe.toml` |
| 材质数据块 | `<baseName>.material_data.toml` | `Sword.material_data.toml` |
| Mesh | `<meshName>.mesh` 或 `mesh.<index>.mesh` | `Body.mesh` |
| 图像 | `<baseName>.<imgName>.<ext>` / 无名图 `<baseName>.image.<index>[.<Usage>].<ext>`，TexConv 直出同名 `.Tex2D` | `Sword.Albedo.png` → `Sword.Albedo.Tex2D` |
| 模型描述 TOML | `<baseName>.<sceneN>.model.toml`（单场景：`<baseName>.model.toml`） | `Sword.scene0.model.toml` |

名称会经过 `SanitizeName()` 清理（去除非法字符）。

---

### `.geometry` 二进制格式

基于 **MiniPack** 容器格式，由 `minipack_writer` 库生成（自研二进制打包库）。包含：

- 顶点各属性通道的原始字节数据（按 VkFormat 编码）
- 可选索引缓冲（U8/U16/U32）
- 包围体数据（`PackedBounds`）

### 原生 TOML 材质输出（阶段四起）

逐材质 `.material` JSON 已废弃。转换器现在直出引擎原生格式：

**1. `GLTF.<baseName>.<matName>.recipe.toml`** —— 每 PBR 材质一份，域固定 `StandardOpaque`，
只声明该材质实际引用的贴图槽（`base_color`/`normal`/`orm`/`emissive`），`asset` 指向同目录
Tex2D 名干：

```toml
# Generated by GLTFConvert (source material index 0, glTF name "HoseMat").
schema = 1
name = "GLTF.FlightHelmet.HoseMat"
domain = "StandardOpaque"

[[textures]]
name = "base_color"
asset = "FlightHelmet.image.2.BaseColor.Tex2D"
auto_mipmaps = true
```

`.model.toml` 的材质项保存每材质的确切 recipe 路径及可选 material_data 路径与行号；烘焙后改由
AssetID 绑定。无名/重名材质使用稳定下标生成身份；已存在的 recipe / material_data / 贴图
默认保留不覆盖，显式引用原文件。

**2. `<baseName>.material_data.toml`** —— PBRSurface 因子块，`[[rows]]` 顺序 = glTF
`materials[]` 下标（非 PBR 行写默认值占位）：

```toml
schema = 1
name = "GLTF.Sword"
target = "PBRSurface"

[[rows]]
base_color = [0.8, 0.8, 0.8, 1.0]
metallic = 0.0
roughness = 0.5
normal_scale = 1.0
```

特殊口径：
- 源 `occlusionTexture` 与 `metallicRoughnessTexture` 不同图时，`orm` 槽只接 metalRough，
  配方内写 WARNING 注释并 stderr 提示（AO 需离线重打包，如 DamagedHelmet 方案）。
- `alphaMode` 非 Opaque 时仍按 StandardOpaque 出配方，注释与 stderr 提示需手工调整。

### `.mesh` JSON 格式

```json
{
  "index": 0,
  "name": "Body",
  "primitives": [
    { "primitiveIndex": 3, "geometry": "Sword.0.geometry", "material": "Sword.Metal.0.material" }
  ]
}
```

### `.model.toml` 作者态描述（AssetBakeTool 输入）

GLTFConvert 输出可读的作者态 TOML，不直接生成运行时 `.model`。`[import]` 保存输入 `.gltf` / `.glb` 的原始路径、绝对路径兜底、`scene_index` 与关键导出参数，供未来 Re-import 工具使用。烘焙器忽略 `[import]`，不会把源场景文件作为运行时依赖。

模型结构以 `[[names]]`、`[[trs]]`、`[[bounds]]`、`[[nodes]]`、`[[geometries]]`、`[[materials]]`、`[[primitives]]` 记录；`file`、`recipe`、`data` 为相对 `.ModelAsset` 目录的路径。未实现的碰撞体、阴影代理、骨骼与动画能力目前只保留未来扩展位置，不输出或消费虚构数据。

单场景输出 `<base>.model.toml`；多场景按索引输出 `<base>.sceneN.model.toml`。离线 `AssetBakeTool` 将其与 `.recipe.toml`、`.material_data.toml` 烘焙为运行时 GUID 二进制 `.model`、`.recipe.fb`、`.material_data.fb`。

```toml
schema = 1
kind = "model"

[import]
source = "models/hero.glb"
source_absolute = "E:/project/models/hero.glb"
scene_index = 0

[import.options]
normal_format = "V2UN8"
cluster_lod = false

[model]
name_index = 0
bounds_index = 0
roots = [0]

[[geometries]]
original_index = 0
file = "hero.geometry"
```
## 图像处理

图像导出时会对每张图像推断其主要用途（`ImageUsage`），支持的用途类别：

`BaseColor`, `MetallicRoughness`, `Normal`, `Occlusion`, `Emissive`, `Specular`, `SpecularColor`, `Clearcoat`, `ClearcoatRoughness`, `ClearcoatNormal`, `SheenColor`, `SheenRoughness`, `Transmission`, `DiffuseTransmission`, `Thickness`, `Anisotropy`, `Iridescence`, `IridescenceThickness`, `Unknown`

如果检测到 `TexConv.exe`（DirectXTex 配套工具），则优先调用其进行格式转换；否则直接复制原始文件。

---

## 几何体去重机制

`gltf::BuildUniqueGeometryMapping()` 对所有 `GLTFPrimitive` 进行去重分析，相同 accessor 来源的几何体映射到同一个 `pure::Geometry` 条目，避免重复存储。

`UniqueGeometryMapping` 维护 `primitiveIndex → uniqueGeometryIndex` 的映射关系，供后续 `BuildPrimitives()` 使用。

---

## 坐标系约定

- **GLTF 原始坐标系**：Y-up，右手系
- **ULRE 引擎坐标系**：Z-up
- **转换时机**：在 `ImportFastGLTF()` 完成后、`ConvertFromGLTF()` 之前，分别对节点变换矩阵和顶点 position/normal 等属性执行旋转

---

## 与引擎的集成点

| 输出文件 | 引擎侧用途 |
|---|---|
| `.geometry` | 顶点/索引缓冲加载，VkFormat 直接对应 Vulkan 管线属性 |
| `GLTF.<base>.<mat>.recipe.toml` | 引擎原生材质配方（贴图槽 → Tex2D 绑定） |
| `<base>.material_data.toml` | PBRSurface 因子块（行序 = glTF 材质下标） |
| `.mesh` | Mesh 与 Primitive 的组合关系，供场景节点引用 |
| `.model.toml` | 可读模型描述与 Re-import 源信息，作为离线 bake 输入 |
| `.model` | AssetBakeTool 输出的 GUID 二进制场景树，供运行时加载 |

---

## 扩展性说明

- `pure::Material` 为虚基类，可派生新材质类型；配方导出在 `exporters::ExportNativeMaterials`
  按 `PBRMaterial` 字段映射（`toJson()` 用于 `.mesh` JSON 输出）
- `.geometry` 与 `.mesh` 的 MiniPack 数据仍由 GLTFConvert 导出；`.model` 只由 AssetBakeTool 生成
- `ImageUsage` 枚举和 `BuildImageUsage()` 可扩展支持新 KHR 纹理扩展的用途分类
- 静态路径（`--no-meshlet`）使用 `meshopt_optimizeVertexCache/Overdraw/VertexFetchRemap` 重排索引与顶点
- 蒙皮/Morph 块与骨骼/动画/碰撞文件均为独立扩展，不改变 `.geometry` v5 既有头与 `.model` 契约；默认开关关闭时输出不变
- 碰撞插件使用 CMCore 的 `InitPlugIn` 和版本化 `GetInterface`；插件结果由插件自身释放，不跨 CRT 转移所有权。
- `GLTFConvertCore.h` 使用 CMCore 的 `hgl/platform/Export.h`；使用该 C ABI 的外部代码需包含 CMCore 的头文件目录。
