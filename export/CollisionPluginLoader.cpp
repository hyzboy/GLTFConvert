#include "CollisionPluginLoader.h"

#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <iostream>
#include <string>
#include <vector>

#ifdef _WIN32
    #include <windows.h>
#else
    #include <dlfcn.h>
    #include <unistd.h>
#endif

namespace exporters
{
    namespace
    {
        struct LoadedPlugin
        {
            void *module = nullptr;
            const GLTFConvertCollisionProvider *provider = nullptr;
        };

        std::vector<LoadedPlugin> &Plugins()
        {
            static std::vector<LoadedPlugin> plugins;
            return plugins;
        }

        std::vector<std::filesystem::path> PluginSearchDirs()
        {
            std::vector<std::filesystem::path> dirs;

            const char *envDir = std::getenv("GLTFCONVERT_COLLISION_PLUGIN_DIR");
            if (envDir && envDir[0] != '\0')
                dirs.emplace_back(envDir);

#ifdef _WIN32
            wchar_t buf[MAX_PATH] = {0};
            if (GetModuleFileNameW(nullptr, buf, MAX_PATH) > 0)
                dirs.emplace_back(std::filesystem::path(buf).parent_path());

            HMODULE self = nullptr;
            if (GetModuleHandleExW(
                    GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                    reinterpret_cast<LPCWSTR>(&PluginSearchDirs), &self) && self)
            {
                if (GetModuleFileNameW(self, buf, MAX_PATH) > 0)
                    dirs.emplace_back(std::filesystem::path(buf).parent_path());
            }
#else
            char buf[4096] = {0};
            const ssize_t n = readlink("/proc/self/exe", buf, sizeof(buf) - 1);
            if (n > 0)
            {
                buf[n] = '\0';
                dirs.emplace_back(std::filesystem::path(buf).parent_path());
            }
            Dl_info info{};
            if (dladdr(reinterpret_cast<void *>(&PluginSearchDirs), &info) && info.dli_fname)
                dirs.emplace_back(std::filesystem::path(info.dli_fname).parent_path());
#endif

            std::vector<std::filesystem::path> unique;
            for (const auto &d : dirs)
            {
                if (d.empty()) continue;
                bool seen = false;
                for (const auto &u : unique)
                {
                    if (u == d) { seen = true; break; }
                }
                if (!seen) unique.push_back(d);
            }
            return unique;
        }

#ifdef _WIN32
        std::vector<std::filesystem::path> FindPluginFiles(const std::filesystem::path &dir)
        {
            std::vector<std::filesystem::path> files;
            std::error_code ec;
            if (!std::filesystem::is_directory(dir, ec)) return files;
            const std::filesystem::path pattern = dir / L"GLTFConvertCollision*.dll";
            WIN32_FIND_DATAW fd{};
            HANDLE h = FindFirstFileW(pattern.c_str(), &fd);
            if (h == INVALID_HANDLE_VALUE) return files;
            do
            {
                if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) continue;
                files.emplace_back(dir / fd.cFileName);
            } while (FindNextFileW(h, &fd));
            FindClose(h);
            std::sort(files.begin(), files.end());
            return files;
        }
#else
        std::vector<std::filesystem::path> FindPluginFiles(const std::filesystem::path &dir)
        {
            std::vector<std::filesystem::path> files;
            std::error_code ec;
            if (!std::filesystem::is_directory(dir, ec)) return files;
            const std::string prefix = "GLTFConvertCollision";
            for (const auto &entry : std::filesystem::directory_iterator(dir, ec))
            {
                if (!entry.is_regular_file(ec)) continue;
                const std::string name = entry.path().filename().string();
                if (name.rfind(prefix, 0) != 0) continue;
                if (entry.path().extension() != ".so") continue;
                files.push_back(entry.path());
            }
            std::sort(files.begin(), files.end());
            return files;
        }
#endif

        void LoadAllPlugins()
        {
            auto &plugins = Plugins();
            for (const auto &dir : PluginSearchDirs())
            {
                for (const auto &file : FindPluginFiles(dir))
                {
#ifdef _WIN32
                    const HMODULE mod = LoadLibraryW(file.c_str());
                    if (!mod) continue;
                    auto fn = reinterpret_cast<GLTFConvertGetCollisionProviderFn>(
                        GetProcAddress(mod, "GLTFConvert_GetCollisionProvider"));
#else
                    // 留出扩展名兼容: 也接受 libGLTFConvertCollision*.so
                    void *mod = dlopen(file.c_str(), RTLD_NOW | RTLD_LOCAL);
                    if (!mod) continue;
                    auto fn = reinterpret_cast<GLTFConvertGetCollisionProviderFn>(
                        dlsym(mod, "GLTFConvert_GetCollisionProvider"));
#endif
                    if (!fn)
                    {
#ifdef _WIN32
                        FreeLibrary(mod);
#else
                        dlclose(mod);
#endif
                        continue;
                    }
                    const GLTFConvertCollisionProvider *provider = fn();
                    if (!provider || provider->abi_version != GLTFCONV_COLLISION_ABI_VERSION ||
                        !provider->DecomposeConvex || !provider->FreeResult)
                    {
                        std::cerr << "[Collision] Plugin ABI mismatch or incomplete provider: "
                                  << file.string() << "\n";
#ifdef _WIN32
                        FreeLibrary(mod);
#else
                        dlclose(mod);
#endif
                        continue;
                    }
                    plugins.push_back({ mod, provider });
                }
            }
        }
    }

    const GLTFConvertCollisionProvider *GetCollisionPlugin(const char *short_name)
    {
        auto &plugins = Plugins();
        static bool loaded = false;
        if (!loaded)
        {
            loaded = true;
            LoadAllPlugins();
        }
        if (plugins.empty()) return nullptr;
        if (!short_name || short_name[0] == '\0')
            return plugins.front().provider;
        for (const auto &p : plugins)
        {
            if (p.provider->short_name && std::strcmp(p.provider->short_name, short_name) == 0)
                return p.provider;
        }
        return nullptr;
    }
}
