# GLTFConvert 技术文档

## 概述

**GLTFConvert** 是 ULRE 引擎工具链中的 3D 资产转换器，负责将标准 `.gltf` / `.glb` 模型文件转换为引擎专用的 **Pure Model** 格式，并输出到 `.StaticMesh` 目录中。该工具以命令行方式运行，基于 C++20 标准构建，目标平台为 Windows/MSVC，同时支持 GCC/Clang。

---

## 构建系统

### CMake 配置

| 项目 | 值 |
|---|---|
| CMake 最低版本 | 3.16 |
| C++ 标准 | C++20 |
| 构建模式 | MSVC AVX2 + OpenMP(llvm)，支持 Release `/O2 /Oi /Ot` |
| 静态 CRT | 默认开启（`USE_STATIC_CRT=ON`），MSVC `/MT` |

### 构建目标

```
GLTFConvert/
├── PureModel        (STATIC lib)   — 数据模型层 + 导出管线
└── GLTFConvert      (EXECUTABLE)   — GLTF 导入 + 转换 + 导出主程序
```

### 第三方依赖

| 依赖 | 用途 |
|---|---|
| `glm` | 向量/矩阵/四元数数学 |
| `fastgltf` | GLTF/GLB 文件解析 |
| `nlohmann_json` | JSON 序列化/反序列化 |
| `Vulkan SDK` | VkFormat 枚举（顶点属性格式） |
| `minipack_writer` | 二进制打包格式写入器（自研） |
| `TexConv`（可选） | DirectX 纹理格式转换工具，运行期检测 |

---

## 目录结构与模块划分

```
GLTFConvert/
├── gltf/                — GLTF 数据结构 + 入口
│   ├── import/          — GLTF → GLTFModel 导入层
│   └── convert/         — GLTFModel → pure::Model 转换层
├── pure/                — 引擎 Pure Model 数据结构
├── export/              — pure::Model → 文件导出管线
├── math/                — 边界体积、变换工具
├── common/              — 顶点属性、格式、索引类型等公共定义
├── TexConv.h/.cpp       — TexConv 外部工具封装
└── main_gltf.cpp        — 程序入口
```

---

## 命令行用法

```
GLTFConvert [--no-images | --images-only] [--allow-u8-indices] <input.gltf|.glb> [output_dir]
```

| 参数 | 说明 |
|---|---|
| `<input>` | 输入的 `.gltf` 或 `.glb` 文件路径 |
| `[output_dir]` | 输出目录（可选，默认与输入文件同目录） |
| `--no-images` | 跳过图像导出 |
| `--images-only` | 仅导出图像，跳过几何/材质/场景 |
| `--allow-u8-indices` | 允许 uint8 索引缓冲区（默认禁用，推荐 U16/U32） |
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
    IndexType               indexType;           // U8/U16/U32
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

`pure::Model` 是最终导出前的引擎本地表示，由 `PureModel` 静态库定义。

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
│  - BuildSceneExportData│  构建场景导出数据
│  - WriteSceneJson      │  → .json
│  - WriteModelPack      │  → .model 二进制
└────────────────────────┘
```

---

## 输出格式

所有文件输出到 `<output_dir>/<baseName>.StaticMesh/` 目录下。

### 文件命名规则

| 文件类型 | 命名格式 | 示例 |
|---|---|---|
| 几何体 | `<baseName>.<index>.geometry` | `Sword.0.geometry` |
| 材质配方 | `GLTF.<baseName>.<matName>.recipe.toml` | `GLTF.Sword.Metal.recipe.toml` |
| 材质数据块 | `<baseName>.material_data.toml` | `Sword.material_data.toml` |
| Mesh | `<meshName>.mesh` 或 `mesh.<index>.mesh` | `Body.mesh` |
| 图像 | `<baseName>.<imgName>.<ext>` / 无名图 `<baseName>.image.<index>[.<Usage>].<ext>`，TexConv 直出同名 `.Tex2D` | `Sword.Albedo.png` → `Sword.Albedo.Tex2D` |
| 场景 JSON | `<baseName>.<sceneName>.json` | `Sword.Scene.json` |
| 模型 Pack | `<baseName>.<sceneName>.model`（单场景无 sceneName 段：`<baseName>.model`） | `Sword.model` |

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

`.model` 的 `MaterialTable` 直接保存每材质的确切 recipe 路径（及可选 material_data 路径与行号），
装配端不再按名称匹配。无名/重名材质使用稳定下标生成身份；已存在的 recipe / material_data / 贴图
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

### `.json` 场景格式（调试可读）

节点变换**只有 TRS**（唯一真源，无 `matrixTable`/局部/世界矩阵）：`nodes[i].trsIndex` 指向 `trsTable`，
**缺省（无该键）= 单位变换**；节点的 local 由该 TRS 展开、world 由父链组合（`world = 父world × local`）。

```json
{
  "sceneNameIndex": 0,
  "nameTable": ["Scene", "RootNode", ...],
  "trsTable": [{ "t": [0,0,0], "r": [1,0,0,0], "s": [1,1,1] }, ...],
  "boundsTable": [{
    "aabbMin": [...], "aabbMax": [...],
    "sphere": [...],
    "obbCenter": [...], "obbAxisX": [...], "obbAxisY": [...], "obbAxisZ": [...], "obbHalf": [...]
  }],
  "rootNodes": [0],
  "nodes": [{
    "originalIndex": 0, "nameIndex": 1,
    "trsIndex": 0, "boundsIndex": 0,
    "primitives": [0], "children": [1, 2]
  }],
  "primitives": [{ "originalIndex": 0, "geometryIndex": 0, "geometryFile": "Sword.0.geometry", "materialIndex": 0 }],
  "materials": [{ "originalIndex": 0, "file": "Sword.Metal.0.material" }],
  "geometries": [{ "originalIndex": 0, "file": "Sword.0.geometry" }]
}
```

### `.model` 二进制格式（MDL3，显式引用且无旧格式兼容）

`.model` 是模型描述合集（Prefab Descriptor），只描述场景装配和资产身份：
- 渲染几何唯一源是同目录独立 `*.geometry`；`PrimitiveTable` 只有 `geometry_index`，
  `GeometryTable` 是几何相对路径唯一归属。
- 材质不使用名称回退：`MaterialTable` 显式保存 recipe 相对路径、可选 material_data
  相对路径与行号；展示名只来自 NameTable，不参与查找。
- 项目从 0 到 1 使用 **MDL3**，不提供 MDL2、SCN2 或内嵌几何旧格式的兼容读取路径。
  旧 `.model` 必须使用当前 GLTFConvert 重新导出。

```text
MDL3 ModelPack
├── ModelPackHeader   (magic='MDL3' 0x334C444D, version_major=3, version_minor=0, flags=1)
└── ModelPayload
    ├── TableDirectory        (type / offset / size / stride)
    ├── 核心装配表            (Name/Node/NodePrim/NodeChild/Root/TRS/Bounds/Primitive/Material/Geometry/StringPool)
    └── 可选描述扩展表        (ModelBoundsSummary/碰撞/阴影代理/灯光/挂点/骨骼/动画...)
```

#### 核心记录（均固定宽度，schema 以 `inc/hgl/scene/mesh/ModelPackFormat.h` / `ModelPackView.h` 为准）

- `PackedPrimitive`（16B）：`original_index / geometry_index / material_index(-1=无材质) / reserved`
- `PackedGeometry`（16B）：`original_index / file_offset / file_length / reserved`
- `PackedMaterial`（32B）：`original_index / name_index(-1=无名) / recipe_offset / recipe_length /
  data_offset / data_length / data_row / flags`
- `PackedNode`（32B）：节点展示名、TRS/bounds 索引、图元区间、子节点区间
- `StringPool` 字符串是 UTF-8 包内相对路径：以 `/` 分隔，不含 `.`/`..`、盘符、前导分隔符、
  反斜杠或 NUL。recipe 必须以 `.recipe.toml` 结尾；data 非空时必须为
  `*.material_data.toml/.mdb/.fb` 且 `data_row>=0`；data 为空时 `data_row==-1`。
- 核心表全部必须存在（可为 0 行）；节点层级必须无环、单父、索引闭合；所有跨表索引和范围严格校验，
  范围检查无 32 位溢出；table stride 必须与行宽一致；目录不得覆盖表。

#### 可选描述扩展表

| type | 名称 | 状态 |
|---|---|---|
| 20 | `ModelBoundsSummary` | 整模型局部 AABB + BoundingSphere（已导出/读取） |
| 21 | `ShadowProxyDesc` | 预留，仅结构校验 |
| 30 | `SimpleColliderTable` | 预留，仅结构校验 |
| 31..34 | 多级凸包表与顶点/索引 Blob | 预留，仅结构校验 |
| 40 / 41 | 灯光 / 命名挂点 | 预留，仅结构校验 |
| 50..54 | 骨骼与动画 Clip/Channel/Keyframe | 预留，仅结构校验 |

保留 type 12..19 视为非法；已知扩展表若存在必须布局合法；未知 type（非保留区间）跳过。
未知版本拒绝。未支持能力只保留结构和空接口，不驱动渲染或物理。

#### 材质导出与手工资产

- 配方名默认 `GLTF.<base>.<sanitized-name>`；无名或重名使用稳定下标消歧。
  `ModelExportPack` 与 `NativeMaterialExport` 共用同一命名函数，图元材质索引直接指向
  `MaterialTable` 行；数据块行号 = glTF 原材质下标。
- 导出时若目标 recipe / material_data / `.Tex2D` 已存在则不覆盖，包显式继续引用已有文件；
  DamagedHelmet 手工 ORM 等人工资产得到保留。非 PBR 材质写出显式预期 recipe 路径但不伪造配方文件。
- 装配端由 `ResolveSelfContainedModelMaterials` 按显式路径读取，不扫描目录、不按名匹配；
  调用方显式 `recipe` / `recipe_table` 覆盖仍优先。

#### 运行时加载与错误处理

1. `ParseModelPack` 作为单一入口校验 header、目录、核心表、索引与扩展；失败拒绝整包并报告错误码/表/行。
2. 几何按 `Primitive.geometry_index -> GeometryTable` 加载并按 GeometryTable 行缓存复用；
   任一几何失败导致模型装配失败，不发布部分成功模型。
3. 依赖图和加载计划使用同一视图生成几何、recipe、material_data 边；编译计划只读字节，
   缺失 recipe 时不伪造计划成功，装配时分类回退。
4. 材质资源故障局部降级为 `ErrorChecker3D` 分类棋盘格并写日志，保留 `errors` 状态：

| 错误种类 | 触发 | 颜色 |
|---|---|---|
| `MissingMaterialSource` | recipe 缺失/无法加载/无可用来源 | 洋红 |
| `UnknownMaterialDomain` | 领域不可解析 | 橙 |
| `MissingTextureResource` | 必需纹理资源缺失/文件不存在 | 青 |
| `MissingMaterialData` | material_data 缺失或解析失败 | 红 |
| `InvalidMaterialDataRow` | 行号越界或绑定失败 | 棕 |
| `MissingVertexNormal` / `MissingTextureUV` | 几何顶点格式缺法线/UV | 黄 / 蓝 |

---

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
| `.model` | 运行时快速加载的场景树（节点变换、包围体、Primitive 文件列表） |
| `.json` | 调试/编辑器可读的场景数据（与 `.model` 内容等价） |

---

## 扩展性说明

- `pure::Material` 为虚基类，可派生新材质类型；配方导出在 `exporters::ExportNativeMaterials`
  按 `PBRMaterial` 字段映射（`toJson()` 仍用于 `.mesh`/`.model` JSON 调试输出）
- MiniPack 格式以 Entry 名称为键，新增数据流只需添加新 Entry，向后兼容
- `ImageUsage` 枚举和 `BuildImageUsage()` 可扩展支持新 KHR 纹理扩展的用途分类
