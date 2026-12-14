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

材质名匹配依赖 `.model` MaterialTable 中保留的 `<base>.<idx>.<matName>.material`
文件名字符串（文件本身不再落盘，仅承载名字）；无名材质无法按名匹配，只能走单配方目录回退。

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

### `.model` 二进制格式（MDL2，I/O 最小化重设计）

当前格式可用，但运行时仍需要根据文件名再读取多个 `.geometry` 文件，磁盘 I/O 次数偏多。  
建议新增 **ScenePackV2**（保留 V1 兼容读取），目标是：

- `MiniPackReader` 路径：**最多两次读取**（一次 Header，一次连续 Payload）
- `MiniPackMemory` 路径：**一次 mmap** 后全部基于指针解包
- CPU 侧尽量不做二次打包，不创建临时 `vector<byte>`
- 让几何/索引数据在文件内连续布局，便于直接上传显存

#### MDL2 逻辑布局（模型描述合集）

`.model` 是模型描述合集（Prefab Descriptor），**不内嵌渲染几何**：

```text
MDL2 ModelPack
├── ModelPackHeader   (固定大小，magic = 'MDL2')
└── ModelPayload
    ├── TableDirectory        (type / offset / size / stride)
    ├── 核心装配表            (Name/Node/TRS/Bounds/Primitive/Material/Geometry/StringPool)
    └── 可选描述扩展表        (ModelBoundsSummary/碰撞/阴影代理/灯光/挂点/骨骼/动画...)
```

几何的唯一数据源是同目录的独立 `*.geometry` 文件；`PrimitiveTable.geometry_index`
指向 `GeometryTable`，后者用 `StringPool` 保存外部 `.geometry` 文件名。
因此重烘或替换 `.geometry` 不再产生第二份内嵌副本，也不会出现 `.model` 与
`.geometry` 不同步的问题。

#### MDL2 Header（示意）

```cpp
struct ModelPackHeader
{
  uint32_t magic;            // 'MDL2'
  uint16_t version_major;    // 2
  uint16_t version_minor;    // 0
  uint32_t flags;            // bit0: little-endian
  int32_t  model_name_index; // in NameTable

  uint32_t node_count;
  uint32_t root_count;
  uint32_t primitive_count;
  uint32_t material_count;
  uint32_t geometry_count;

  uint32_t dir_offset;       // TableDirectory 在 ModelPayload 内的偏移
  uint32_t dir_count;
  uint32_t payload_size;
  uint32_t reserved;
};
```

#### TableDirectory（统一索引）

每个表都用 `(type, offset, size, stride)` 描述，读取端不需要 `FindFile` 多次查找。

```cpp
struct ModelTableDesc
{
  uint32_t type;      // ModelTableType（1..11 核心，20..54 扩展）
  uint32_t offset;    // 相对 ModelPayload 起始
  uint32_t size;      // 字节数
  uint32_t stride;    // 定长表的元素大小，变长表填 0
};
```

#### 核心装配表

- `NameTable`：节点/材质/挂点/动画名池
- `NodeTable` + `NodePrimIndex` + `NodeChildIndex` + `RootIndex`：场景树
- `TRSTable`：局部 TRS（40B/行，产物不存矩阵）
- `BoundsTable`：节点/图元局部包围体
- `PrimitiveTable`：引用 `GeometryTable` 的 `geometry_index` 与材质索引
- `GeometryTable`：外部 `.geometry` 文件名（`StringPool` 偏移）
- `MaterialTable`：材质名（`StringPool` 偏移）
- `StringPool`：统一字符串池，所有名称/URI 只存 `(offset,length)`

#### 可选描述扩展表（全部可选，未知表跳过）

| type | 名称 | 说明 |
|---|---|---|
| 20 | `ModelBoundsSummary` | 整模型局部 AABB + BoundingSphere（当前已导出） |
| 21 | `ShadowProxyDesc` | 阴影代理指定：原几何/简单体/凸包/外部低模 |
| 30 | `SimpleColliderTable` | Sphere/Box/Capsule/Cylinder/TaperedCapsule（面向 JoltPhysics） |
| 31..34 | `ConvexHullLodTable` / `ConvexHullTable` / 顶点/索引 Blob | 多级凸包（Level 0 最精细，数值越大越粗） |
| 40 | `LightTable` | glTF `KHR_lights_punctual` 灯光描述（占位） |
| 41 | `SocketTable` | 命名挂点（占位） |
| 50..54 | `SkeletonTable` / `JointTable` / 动画 Clip/Channel/Keyframe | 骨骼与关键帧/帧动画预留（占位） |

未支持的能力只保留格式、空解析占位与运行时只读空接口，不驱动当前渲染或物理。

#### 与 MiniPack 的对接方式

`ModelPackHeader` 与 `ModelPayload` 作为两个 MiniPack Entry 存储：前者为固定头，
后者包含 TableDirectory、全部核心表和可选扩展表。`MiniPackMemory` 可一次映射后
用指针视图直接访问，不需要二次拷贝。

#### 运行时加载路径

1. 读取/映射 Header 与单一 Payload，校验 magic/version/目录
2. 核心表用指针视图直接解析节点树、图元和材质引用
3. 解析 `ModelBoundsSummary`（若存在）与已知扩展占位
4. 将 `PrimitiveTable`/`GeometryTable` 的外部 `.geometry` 引用交给几何流送系统异步加载

#### 兼容策略

旧版含 `GeometryViewTable(12)` / `GeometryBlob(13)` 的 MDL2 包不再新导出，
运行时在迁移收口后拒绝并提示重新烘焙；扩展表均为可选，缺省即空描述。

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
