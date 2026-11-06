#pragma once

#include <string>
#include "ModelExportData.h"
#include "ModelExportCollect.h"

namespace exporters
{
    // Build exported primitive entries
    // 几何文件名由几何表提供（见 ModelExportBuild 的链接步），此处不再生成。
    void BuildPrimitivesExport(const CollectedIndices &ci,
                               ModelExportData &outData);
}
