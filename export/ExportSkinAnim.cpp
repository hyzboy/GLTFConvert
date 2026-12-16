#include "ExportSkinAnim.h"

#include "pure/Model.h"
#include "SanitizeName.h"
#include "mini_pack_builder.h"

#include <cstring>
#include <iostream>
#include <string>
#include <vector>

namespace exporters
{
    namespace
    {
        struct SkeletonHeader
        {
            uint32_t magic;        // 'S','K','E','L'
            uint32_t version;      // 1
            uint32_t joint_count;
            int32_t  skeleton_root;
        };

        struct AnimChannelMeta
        {
            int32_t  node;
            uint32_t path;          // 0=T 1=R 2=S 3=weights
            uint32_t interpolation; // 0=Linear 1=Step 2=CubicSpline
            uint32_t time_count;
            uint32_t value_count;
            uint32_t value_stride;  // floats per keyframe (CubicSpline = 3x components)
            uint32_t target_count;  // weights path: morph targets per keyframe
        };

        struct AnimHeader
        {
            uint32_t magic;        // 'A','N','I','M'
            uint32_t version;      // 2 (adds value_stride/target_count to channel meta)
            uint32_t channel_count;
            uint32_t reserved;
        };

        bool WritePack(const std::filesystem::path &path, MiniPackBuilder &builder)
        {
            std::string err;
            auto writer = create_file_writer(path.string());
            if (!writer) return false;
            MiniPackBuildResult result;
            return builder.build_pack(writer.get(), false, result, err);
        }

        bool WriteSkeleton(const pure::Model &model, const std::filesystem::path &targetDir,
                           const pure::SkinAsset &skin, const std::string &baseName, size_t index, size_t total,
                           std::string &outName, std::string &outFile)
        {
            (void)model;
            MiniPackBuilder builder;
            std::string err;
            SkeletonHeader hdr{ 0x4C454B53u, 1u, static_cast<uint32_t>(skin.joint_nodes.size()), skin.skeleton_root };
            builder.add_entry_from_buffer("SkeletonHeader", &hdr, sizeof(hdr), err);

            std::vector<char> names;
            for (const auto &n : skin.joint_names)
            {
                names.insert(names.end(), n.begin(), n.end());
                names.push_back('\0');
            }
            if (!names.empty())
                builder.add_entry_from_buffer("SkeletonNames", names.data(), static_cast<uint32_t>(names.size()), err);

            if (!skin.joint_parents.empty())
                builder.add_entry_from_buffer("SkeletonParents", skin.joint_parents.data(),
                    static_cast<uint32_t>(skin.joint_parents.size() * sizeof(int32_t)), err);
            if (!skin.joint_nodes.empty())
                builder.add_entry_from_buffer("SkeletonNodes", skin.joint_nodes.data(),
                    static_cast<uint32_t>(skin.joint_nodes.size() * sizeof(int32_t)), err);

            std::vector<float> bind;
            bind.reserve(skin.bind_pose.size() * 10);
            for (const auto &t : skin.bind_pose)
            {
                bind.push_back(t.translation.x); bind.push_back(t.translation.y); bind.push_back(t.translation.z);
                bind.push_back(t.rotation.x); bind.push_back(t.rotation.y); bind.push_back(t.rotation.z); bind.push_back(t.rotation.w);
                bind.push_back(t.scale.x); bind.push_back(t.scale.y); bind.push_back(t.scale.z);
            }
            if (!bind.empty())
                builder.add_entry_from_buffer("SkeletonBindTRS", bind.data(),
                    static_cast<uint32_t>(bind.size() * sizeof(float)), err);
            if (!skin.inverse_bind_matrices.empty())
                builder.add_entry_from_buffer("SkeletonInverseBind", skin.inverse_bind_matrices.data(),
                    static_cast<uint32_t>(skin.inverse_bind_matrices.size() * sizeof(float)), err);

            std::string name = skin.name.empty() ? ("skin" + std::to_string(index)) : SanitizeName(skin.name);
            std::string fileName = (total == 1 && skin.name.empty()) ? baseName : (baseName + "." + name);
            fileName += ".skeleton";
            if (!WritePack(targetDir / fileName, builder))
            {
                std::cerr << "[Export] Failed to write skeleton: " << fileName << "\n";
                return false;
            }
            outName = name;
            outFile = fileName;
            return true;
        }

        bool WriteAnimation(const std::filesystem::path &targetDir, const pure::AnimAsset &anim,
                            const std::string &baseName, size_t index,
                            std::string &outName, std::string &outFile)
        {
            MiniPackBuilder builder;
            std::string err;
            AnimHeader hdr{ 0x4D494E41u, 2u, static_cast<uint32_t>(anim.channels.size()), 0u };
            builder.add_entry_from_buffer("AnimationHeader", &hdr, sizeof(hdr), err);

            for (size_t ci = 0; ci < anim.channels.size(); ++ci)
            {
                const auto &ch = anim.channels[ci];
                AnimChannelMeta meta{ ch.node, ch.path, ch.interpolation,
                                      static_cast<uint32_t>(ch.times.size()), static_cast<uint32_t>(ch.values.size()),
                                      ch.value_stride, ch.target_count };
                const std::string prefix = "channel_" + std::to_string(ci);
                builder.add_entry_from_buffer((prefix + "_meta").c_str(), &meta, sizeof(meta), err);
                if (!ch.times.empty())
                    builder.add_entry_from_buffer((prefix + "_times").c_str(), ch.times.data(),
                        static_cast<uint32_t>(ch.times.size() * sizeof(float)), err);
                if (!ch.values.empty())
                    builder.add_entry_from_buffer((prefix + "_values").c_str(), ch.values.data(),
                        static_cast<uint32_t>(ch.values.size() * sizeof(float)), err);
            }

            std::string name = anim.name.empty() ? ("anim" + std::to_string(index)) : SanitizeName(anim.name);
            const std::string fileName = baseName + "." + name + ".anim";
            if (!WritePack(targetDir / fileName, builder))
            {
                std::cerr << "[Export] Failed to write animation: " << fileName << "\n";
                return false;
            }
            outName = name;
            outFile = fileName;
            return true;
        }
    }

    std::vector<ExportedSkeletonRef> ExportSkeletons(const pure::Model &model, const std::filesystem::path &targetDir)
    {
        std::vector<ExportedSkeletonRef> refs;
        const std::string baseName = model.GetBaseName();
        for (size_t i = 0; i < model.skins.size(); ++i)
        {
            std::string name, file;
            if (!WriteSkeleton(model, targetDir, model.skins[i], baseName, i, model.skins.size(), name, file))
                continue;
            ExportedSkeletonRef ref;
            ref.name = name;
            ref.file = file;
            ref.skeletonRootNode = model.skins[i].skeleton_root;
            refs.push_back(std::move(ref));
        }
        return refs;
    }

    std::vector<ExportedAnimationRef> ExportAnimations(const pure::Model &model, const std::filesystem::path &targetDir)
    {
        std::vector<ExportedAnimationRef> refs;
        const std::string baseName = model.GetBaseName();
        for (size_t i = 0; i < model.animations.size(); ++i)
        {
            std::string name, file;
            if (!WriteAnimation(targetDir, model.animations[i], baseName, i, name, file))
                continue;
            ExportedAnimationRef ref;
            ref.name = name;
            ref.file = file;
            refs.push_back(std::move(ref));
        }
        return refs;
    }
}
