#pragma once
#include <filesystem>
namespace exporters { struct ModelExportData; bool WriteModelJson(const ModelExportData &data, const std::filesystem::path &filePath); }
