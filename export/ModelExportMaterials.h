#pragma once

#include <unordered_map>
#include <string>

#include "ModelExportData.h"
#include "ModelExportCollect.h"
#include "ModelExportNames.h"

namespace pure { struct Model; }

namespace exporters
{
    void BuildMaterials(const pure::Model &model,
                        const CollectedIndices &ci,
                        std::unordered_map<std::string, int32_t> &nameToIndex,
                        ModelExportData &outData);
}
