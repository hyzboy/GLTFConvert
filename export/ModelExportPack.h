#pragma once
#include <filesystem>
namespace exporters { struct ModelExportData; bool WriteModelPack(const ModelExportData &data, const std::filesystem::path &filePath); }
