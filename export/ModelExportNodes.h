#pragma once

#include <vector>
#include <unordered_map>
#include <glm/glm.hpp>

#include "ModelExportData.h"
#include "ModelExportCollect.h"
#include "ModelExportTransforms.h"
#include "ModelExportNames.h"

namespace pure { struct Model; }

namespace exporters
{
    void BuildNodes(const pure::Model &model,
                    const CollectedIndices &ci,
                    const RemapTables &remap,
                    std::unordered_map<std::string, int32_t> &nameToIndex,
                    ModelExportData &outData);
}
