#include "ModelExportMaterials.h"

#include "pure/Model.h"
#include <filesystem>
#include "ExportFileNames.h"
#include "NativeMaterialExport.h"
#include "ModelExportNames.h"

namespace exporters
{
    void BuildMaterials(const pure::Model &model,
                        const CollectedIndices &ci,
                        std::unordered_map<std::string, int32_t> &nameToIndex,
                        ModelExportData &outData)
    {
        outData.materials.reserve(ci.materials.size());
        const std::string dataFile = model.materials.empty() ? std::string() : MakeNativeMaterialDataFileName(model);

        for (int32_t originalMat : ci.materials)
        {
            const auto &mat = model.materials[originalMat];
            ModelMaterialExport me;
            me.originalIndex = originalMat;
            me.nameIndex = mat ? GetOrAddName(nameToIndex, outData.nameTable, mat->name) : -1;
            me.file = MakeNativeRecipeFileName(model, static_cast<std::size_t>(originalMat));
            me.dataFile = dataFile;
            me.dataRow = originalMat;
            outData.materials.push_back(std::move(me));
        }
    }
}
