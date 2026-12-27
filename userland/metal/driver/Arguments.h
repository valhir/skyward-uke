// SPDX-License-Identifier: BSD-2-Clause-Patent
// What a client has bound for one stage, and how it becomes the record the stage's function reads. A set costs a store and a count; a
// draw or dispatch after one writes a new record with exactly what the function uses.
#pragma once
#import "Buffer.h"
#import "Pipeline.h"
#import "Texture.h"

NS_ASSUME_NONNULL_BEGIN

struct BoundBuffer {
    uint64_t start, length, offset;                    // where it starts, and what of it is bound
    AdrenoMemory *__unsafe_unretained _Nullable memory;                 // null when all that is known is its address
    uint32_t stride;                                   // of its elements, when the pipeline leaves that to the encoder

    uint64_t address() const { return start + offset; }
    uint64_t bytes() const { return offset < length ? length - offset : 0; }
};

// What only a kernel has: its grid, and the lengths of the threadgroup memory bound for it, which goes after what the function declares.
struct KernelArguments {
    const shader::Grid &grid;
    const uint32_t *threadgroupBytes;
    uint32_t threadgroupStart;
};

class StageArguments {
public:
    // The callers see to it that the objects live, so the table holds plain pointers.
    void setBuffer(AdrenoBuffer *_Nullable buffer, NSUInteger offset, NSUInteger index, NSUInteger stride = 0) {
        if (index >= 31) return;
        _buffers[index] = buffer ? BoundBuffer{buffer->_address, buffer->_length, offset, buffer->_memory, uint32_t(stride)} : BoundBuffer{};
        _bufVersion[index] = ++_vbVersion;
        _bufDirty |= uint32_t(1) << index;
        _version++;
    }
    void setAddress(uint64_t address, uint64_t bytes, NSUInteger index, NSUInteger stride = 0) {
        if (index >= 31) return;
        _buffers[index] = {address, bytes, 0, nil, uint32_t(stride)};
        _bufVersion[index] = ++_vbVersion;
        _bufDirty |= uint32_t(1) << index;
        _version++;
    }
    void setBufferOffset(NSUInteger offset, NSUInteger index) {
        if (index >= 31) return;
        _buffers[index].offset = offset;
        _bufVersion[index] = ++_vbVersion;
        _bufDirty |= uint32_t(1) << index;
        _version++;
    }
    void setStride(NSUInteger stride, NSUInteger index) {
        if (index >= 31) return;
        _buffers[index].stride = uint32_t(stride);
        _bufVersion[index] = ++_vbVersion;
        _bufDirty |= uint32_t(1) << index;
    }
    void setTexture(AdrenoTexture *_Nullable texture, NSUInteger index) { setTexture(texture ? texture->_slot : 0, texture, index); }
    void setTextureSlot(uint32_t slot, NSUInteger index) { setTexture(slot, nil, index); }
    void setSampler(uint32_t slot, NSUInteger index) {
        if (index >= 16) return;
        _samplers[index] = slot;
        _sampDirty |= uint16_t(1) << index;
        _texSampVersion++;
        _version++;
    }
    // Clears only slots written since construction/last reset (avoids zeroing ~3.4 KiB per pass).
    void reset() {
        forEachBit(_bufDirty, [&](unsigned i) {
            _buffers[i] = {};
            _bufVersion[i] = 0;
        });
        _bufDirty = 0;
        for (int half = 0; half < 2; half++) {
            forEachBit(_texDirty[half], [&](unsigned i) { _textures[64 * half + i] = {}; });
            _texDirty[half] = 0;
        }
        forEachBit(_sampDirty, [&](unsigned i) { _samplers[i] = 0; });
        _sampDirty = 0;
        _coded = 0;
        _version = 1;
        _vbVersion = 1;
        _texSampVersion = 1;
    }

    const BoundBuffer &buffer(unsigned index) const {
        static constexpr BoundBuffer empty = {};
        return index < 31 ? _buffers[index] : empty;
    }
    uint32_t textureSlot(unsigned index) const { return index < 128 ? _textures[index].slot : 0; }
    uint32_t sampler(unsigned index) const { return index < 16 ? _samplers[index] : 0; }
    // The textures the function uses that hold codes.
    uint64_t coded(const shader::Arguments &arguments) const { return _coded & arguments.textures[0]; }

    uint64_t version() const { return _version; }      // another after every change, and never zero
    uint64_t vbVersion() const { return _vbVersion; }
    uint64_t bufferVersion(unsigned index) const { return index < 31 ? _bufVersion[index] : 0; }
    uint64_t texSampVersion() const { return _texSampVersion; }

    // Writes a record and returns its address.
    uint64_t write(Upkeep &upkeep, const StageInterface &stage, const KernelArguments *_Nullable kernel,
                   const shader::TessellationFactors *_Nullable factors) const {
        const shader::Arguments &arguments = stage.arguments;
        const uint32_t bytes = arguments.bytes();
        if (!bytes) return 0;
        const Slice record = upkeep.allocate(bytes);
        auto *address = static_cast<uint64_t *>(record.contents);
        if (!arguments.buffersApart) forEachBit(arguments.buffers, [&](unsigned i) { *address++ = _buffers[i].address(); });
        auto *word = reinterpret_cast<uint32_t *>(address);
        for (int half = 0; half < 2; half++) forEachBit(arguments.textures[half], [&](unsigned i) { *word++ = _textures[64 * half + i].slot; });
        for (int half = 0; half < 2; half++)
            forEachBit(arguments.writtenTextures[half], [&](unsigned i) {
                const AdrenoTexture *texture = _textures[64 * half + i].texture;
                if (texture && !texture->_shadersWrite)
                    logRefusal([NSString stringWithFormat:@"a shader's writes to a texture of pixel format %lu, usage %#lx",
                                                          texture->_shape.pixelFormat, texture->_shape.usage]);
            });
        forEachBit(arguments.samplers, [&](unsigned i) { *word++ = i < 16 ? _samplers[i] : stage.constantSamplers[i - 16]; });
        if (kernel) {
            uint32_t start = kernel->threadgroupStart;
            forEachBit(arguments.threadgroupBuffers, [&](unsigned i) {
                *word++ = start;
                start += (kernel->threadgroupBytes[i] + 15) & ~15u;
            });
        }
        forEachBit(arguments.codedTextures, [&](unsigned i) {
            const AdrenoTexture *texture = _textures[i].texture;
            if (texture && texture->_codes) memcpy(word, texture->_codes.get(), sizeof(shader::TextureCodes));
            else memset(word, 0, sizeof(shader::TextureCodes));
            word += sizeof(shader::TextureCodes) / sizeof *word;
        });
        if (kernel && arguments.readsGrid) memcpy(word, &kernel->grid, sizeof kernel->grid);
        if (factors) memcpy(static_cast<char *>(record.contents) + arguments.factorsOffset(), factors, sizeof *factors);
        return record.address;
    }

    // Writes the table of buffers of a function that has them apart (DrawCommands), and returns its address.
    uint64_t writeBuffers(Upkeep &upkeep, const shader::Arguments &arguments) const {
        const uint32_t count = std::bit_width(arguments.buffers);
        if (!count) return 0;
        struct Entry { uint64_t address, unused; };
        static_assert(sizeof(Entry) == shader::bufferTableStride);
        const Slice table = upkeep.allocate(count * sizeof(Entry));
        for (uint32_t i = 0; i < count; i++) static_cast<Entry *>(table.contents)[i] = {_buffers[i].address(), 0};
        return table.address;
    }

    // Calls VISIT(memory, written) for what the function can reach through its arguments, as far as it is known.
    template <typename Visit> void forEachMemory(const shader::Arguments &arguments, Visit visit) const {
        forEachBit(arguments.buffers, [&](unsigned i) {
            if (_buffers[i].memory) visit(_buffers[i].memory, arguments.writtenBuffers >> i & 1);
        });
        forEachTexture(arguments, [&](AdrenoTexture *__unsafe_unretained texture, bool written) {
            visit(texture->_memory, written);
            if (texture->_second) visit(texture->_second->_memory, false);
        });
    }
    // Calls VISIT(texture, written) for the function's textures that are copies, see AdrenoTexture.
    template <typename Visit> void forEachCopy(const shader::Arguments &arguments, Visit visit) const {
        forEachTexture(arguments, [&](AdrenoTexture *__unsafe_unretained texture, bool written) {
            if (texture->_copied) visit(texture, written);
        });
    }

private:
    struct BoundTexture {
        uint32_t slot;
        AdrenoTexture *__unsafe_unretained _Nullable texture;           // null when all that is known is its slot
    };

    void setTexture(uint32_t slot, AdrenoTexture *_Nullable texture, NSUInteger index) {
        if (index >= 128) return;
        _textures[index] = {slot, texture};
        _texDirty[index >> 6] |= uint64_t(1) << (index & 63);
        if (index < 64) {
            const uint64_t bit = uint64_t(1) << index;
            _coded = texture && texture->_codes ? _coded | bit : _coded & ~bit;
        }
        _texSampVersion++;
        _version++;
    }
    template <typename Visit> void forEachTexture(const shader::Arguments &arguments, Visit visit) const {
        for (int half = 0; half < 2; half++)
            forEachBit(arguments.textures[half], [&](unsigned i) {
                AdrenoTexture *__unsafe_unretained texture = _textures[64 * half + i].texture;
                if (texture) visit(texture, arguments.writtenTextures[half] >> i & 1);
            });
    }

    BoundBuffer _buffers[31] = {};
    uint64_t _bufVersion[31] = {};
    BoundTexture _textures[128] = {};
    uint32_t _samplers[16] = {};
    uint64_t _coded = 0, _version = 1, _vbVersion = 1, _texSampVersion = 1;
    uint32_t _bufDirty = 0;
    uint64_t _texDirty[2] = {};
    uint16_t _sampDirty = 0;
};

// The table an encoder takes a stage's arguments from, and whether the last record it wrote still holds what is in it.
class BoundArguments {
public:
    explicit BoundArguments(const StageArguments &table) : _table(&table) {}
    void set(const StageArguments &table) {
        _table = &table;
        _written = 0;
        _vbWritten = 0;
    }
    const StageArguments &table() const { return *_table; }
    const StageArguments &operator*() const { return *_table; }
    const StageArguments *operator->() const { return _table; }
    bool changed() const { return _table->version() != _written; }
    void written() { _written = _table->version(); }
    void rewrite() { _written = 0; }
    bool vbChanged(uint32_t usedMask) const {
        if (!usedMask) return false;
        if (_vbWritten == 0) return true;
        if (_table->vbVersion() == _vbWritten) return false;
        bool dirty = false;
        forEachBit(usedMask, [&](unsigned i) { dirty |= _table->bufferVersion(i) > _vbWritten; });
        return dirty;
    }
    void vbWritten() { _vbWritten = _table->vbVersion(); }
    void rewriteVb() { _vbWritten = 0; }

private:
    const StageArguments *_table;
    uint64_t _written = 0, _vbWritten = 0;
};

NS_ASSUME_NONNULL_END
