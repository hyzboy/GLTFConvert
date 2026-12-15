#include <fastgltf/core.hpp>
#include <fastgltf/tools.hpp>
#include <vector>
#include <cstring>
#include <cstddef>
#include "gltf/GLTFModel.h"
#include "gltf/import/GLTFImporter.h"

namespace gltf
{
    namespace
    {
        bool CopyAccessorBytes(const fastgltf::Asset &asset, const fastgltf::Accessor &acc,
                               std::vector<std::byte> &out)
        {
            if (!acc.bufferViewIndex || *acc.bufferViewIndex >= asset.bufferViews.size()) return false;
            const auto &bv = asset.bufferViews[*acc.bufferViewIndex];
            if (bv.bufferIndex >= asset.buffers.size()) return false;
            const auto &buf = asset.buffers[bv.bufferIndex];
            const size_t elem = fastgltf::getElementByteSize(acc.type, acc.componentType);
            const size_t stride = bv.byteStride.value_or(elem);
            if (!elem || !acc.count) return false;
            const size_t total = elem * acc.count;
            const size_t start = bv.byteOffset + acc.byteOffset;
            out.resize(total);
            bool ok = false;
            auto copy = [&](const std::byte *base, size_t size) -> bool
            {
                if (start + total > size) return false;
                if (stride == elem) std::memcpy(out.data(), base + start, total);
                else for (size_t i = 0; i < acc.count; ++i) std::memcpy(out.data() + i * elem, base + start + i * stride, elem);
                return true;
            };
            std::visit(fastgltf::visitor{
                [&](const fastgltf::sources::Vector &v) { ok = copy(v.bytes.data(), v.bytes.size()); },
                [&](const fastgltf::sources::Array &a) { ok = copy(a.bytes.data(), a.bytes.size()); },
                [&](const fastgltf::sources::ByteView &b) { ok = copy(b.bytes.data(), b.bytes.size()); },
                [&](const auto &) {} }, buf.data);
            return ok;
        }

        bool DecodeFloats(const fastgltf::Accessor &acc, const std::vector<std::byte> &bytes, std::vector<float> &out)
        {
            const size_t n = acc.count;
            out.clear();
            if (acc.componentType == fastgltf::ComponentType::Float)
            {
                if (bytes.size() % sizeof(float) != 0) return false;
                const size_t count = bytes.size() / sizeof(float);
                out.resize(count);
                std::memcpy(out.data(), bytes.data(), bytes.size());
                return true;
            }
            if (acc.componentType == fastgltf::ComponentType::UnsignedByte)
            {
                out.resize(bytes.size());
                for (size_t i = 0; i < bytes.size(); ++i) out[i] = static_cast<float>(static_cast<uint8_t>(bytes[i])) / (acc.normalized ? 255.0f : 1.0f);
                return true;
            }
            if (acc.componentType == fastgltf::ComponentType::UnsignedShort)
            {
                const size_t count = bytes.size() / 2;
                out.resize(count);
                for (size_t i = 0; i < count; ++i)
                {
                    uint16_t v; std::memcpy(&v, bytes.data() + i * 2, 2);
                    out[i] = static_cast<float>(v) / (acc.normalized ? 65535.0f : 1.0f);
                }
                return true;
            }
            if (acc.componentType == fastgltf::ComponentType::Float && n == 0) return false;
            return false;
        }
    }

    bool ImportSkinAnimations(const fastgltf::Asset &asset, GLTFModel &model)
    {
        for (const auto &s : asset.skins)
        {
            GLTFSkin skin;
            skin.name = s.name;
            skin.skeleton = s.skeleton ? static_cast<int32_t>(*s.skeleton) : -1;
            skin.joints.assign(s.joints.begin(), s.joints.end());
            if (s.inverseBindMatrices && *s.inverseBindMatrices < asset.accessors.size())
            {
                const auto &acc = asset.accessors[*s.inverseBindMatrices];
                std::vector<std::byte> bytes;
                if (CopyAccessorBytes(asset, acc, bytes) && DecodeFloats(acc, bytes, skin.inverseBindMatrices))
                {
                    // keep 16 floats per joint
                }
            }
            if (skin.inverseBindMatrices.empty())
            {
                skin.inverseBindMatrices.assign(skin.joints.size() * 16, 0.0f);
                for (size_t j = 0; j < skin.joints.size(); ++j)
                {
                    skin.inverseBindMatrices[j * 16 + 0] = 1.0f;
                    skin.inverseBindMatrices[j * 16 + 5] = 1.0f;
                    skin.inverseBindMatrices[j * 16 + 10] = 1.0f;
                    skin.inverseBindMatrices[j * 16 + 15] = 1.0f;
                }
            }
            model.skins.push_back(std::move(skin));
        }

        for (const auto &a : asset.animations)
        {
            GLTFAnimation anim;
            anim.name = a.name;
            for (const auto &ch : a.channels)
            {
                if (ch.samplerIndex >= a.samplers.size()) continue;
                const auto &smp = a.samplers[ch.samplerIndex];
                if (smp.inputAccessor >= asset.accessors.size() || smp.outputAccessor >= asset.accessors.size()) continue;
                GLTFAnimChannelData out;
                if (ch.nodeIndex) out.nodeIndex = *ch.nodeIndex;
                switch (ch.path)
                {
                case fastgltf::AnimationPath::Translation: out.path = 0; break;
                case fastgltf::AnimationPath::Rotation: out.path = 1; break;
                case fastgltf::AnimationPath::Scale: out.path = 2; break;
                case fastgltf::AnimationPath::Weights: out.path = 3; break;
                default: continue;
                }
                out.interpolation = static_cast<int>(smp.interpolation);
                std::vector<std::byte> ib, ob;
                if (!CopyAccessorBytes(asset, asset.accessors[smp.inputAccessor], ib)) continue;
                if (!DecodeFloats(asset.accessors[smp.inputAccessor], ib, out.times)) continue;
                if (!CopyAccessorBytes(asset, asset.accessors[smp.outputAccessor], ob)) continue;
                if (!DecodeFloats(asset.accessors[smp.outputAccessor], ob, out.values)) continue;
                anim.channels.push_back(std::move(out));
            }
            model.animations.push_back(std::move(anim));
        }
        return true;
    }
}
