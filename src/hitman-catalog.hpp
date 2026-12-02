// SPDX-License-Identifier: GPL-3.0-only
#pragma once

#include <algorithm>
#include <array>
#include <charconv>
#include <filesystem>
#include <fstream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>
#include <nlohmann/json.hpp>

#include "hitman-inventory-bindings.hpp"

namespace LegacyCatalog {
struct Item {
    std::string title;
    std::string type;
    std::string id;
    LegacyInventory::Guid guid;
};

inline std::vector<std::uint8_t> ReadBytes(std::ifstream& file, std::size_t count) {
    std::vector<std::uint8_t> data(count);
    if (count && !file.read(reinterpret_cast<char*>(data.data()), static_cast<std::streamsize>(count)))
        throw std::runtime_error("Pacchetto RPKG troncato");
    return data;
}

inline std::vector<std::uint8_t> Expand(const std::vector<std::uint8_t>& input, std::size_t expected) {
    std::vector<std::uint8_t> output;
    output.reserve(expected);
    std::size_t pos = 0;
    const auto length = [&](std::size_t count) {
        if (count == 15) {
            unsigned extra;
            do {
                extra = input.at(pos++);
                count += extra;
            } while (extra == 255);
        }
        return count;
    };
    while (pos < input.size()) {
        const auto token = input[pos++];
        const auto literals = length(token >> 4);
        if (literals > input.size() - pos || literals > expected - output.size())
            throw std::runtime_error("Blocco RPKG non valido");
        output.insert(output.end(), input.begin() + pos, input.begin() + pos + literals);
        pos += literals;
        if (pos == input.size())
            break;
        if (input.size() - pos < 2)
            throw std::runtime_error("Distanza LZ4 troncata");
        const auto offset = LegacyOutfits::Read<std::uint16_t>(input.data(), pos);
        pos += 2;
        const auto count = length(token & 15) + 4;
        if (!offset || offset > output.size() || count > expected - output.size())
            throw std::runtime_error("Copia LZ4 non valida");
        for (std::size_t i = 0; i < count; ++i)
            output.push_back(output[output.size() - offset]);
    }
    if (output.size() != expected)
        throw std::runtime_error("Dimensione REPO non valida");
    return output;
}

inline std::vector<std::uint8_t> ReadRepo(const std::filesystem::path& path, bool patch) {
    constexpr auto repositoryHash = 0x00204D1AFD76AB13ull;
    constexpr std::size_t maxEntrySize = 100'000'000;
    using LegacyOutfits::Read;
    std::ifstream file(path, std::ios::binary);
    const auto signature = ReadBytes(file, 4);
    if (std::memcmp(signature.data(), "2KPR", 4) == 0)
        file.seekg(9, std::ios::cur);
    else if (std::memcmp(signature.data(), "GKPR", 4) != 0)
        throw std::runtime_error("Formato RPKG non riconosciuto");

    const auto header = ReadBytes(file, 12);
    const auto count = Read<std::uint32_t>(header.data(), 0);
    const auto headersSize = Read<std::uint32_t>(header.data(), 4);
    const auto metadataSize = Read<std::uint32_t>(header.data(), 8);
    if (count > 900000 || headersSize != count * 20 || metadataSize > maxEntrySize)
        throw std::runtime_error("Tabella RPKG non valida");
    if (patch) {
        const auto deleted = ReadBytes(file, 4);
        file.seekg(static_cast<std::streamoff>(Read<std::uint32_t>(deleted.data(), 0)) * 8, std::ios::cur);
    }

    const auto entries = ReadBytes(file, headersSize);
    for (std::size_t row = 0; row < count; ++row) {
        const auto* entry = entries.data() + row * 20;
        if (Read<std::uint64_t>(entry, 0) != repositoryHash)
            continue;
        const auto metadata = ReadBytes(file, metadataSize);
        std::size_t position = 0;
        for (std::size_t index = 0; index < row; ++index) {
            if (metadata.size() - position < 24)
                throw std::runtime_error("Metadati REPO troncati");
            const auto next = 24ull + Read<std::uint32_t>(metadata.data(), position + 4);
            if (next > metadata.size() - position)
                throw std::runtime_error("Riferimenti REPO non validi");
            position += static_cast<std::size_t>(next);
        }
        if (metadata.size() - position < 24 || std::memcmp(metadata.data() + position, "OPER", 4))
            throw std::runtime_error("Risorsa REPO non valida");
        const auto size = Read<std::uint32_t>(metadata.data(), position + 12);
        const auto flags = Read<std::uint32_t>(entry, 16);
        const auto compressed = flags & 0x3fffffff;
        if (!size || size > maxEntrySize || compressed > maxEntrySize)
            throw std::runtime_error("Risorsa REPO troppo grande");
        file.seekg(static_cast<std::streamoff>(Read<std::uint64_t>(entry, 8)));
        auto data = ReadBytes(file, compressed ? compressed : size);
        if (flags & 0x80000000) {
            constexpr std::array<std::uint8_t, 8> mask{0xdc, 0x45, 0xa6, 0x9c, 0xd3, 0x72, 0x4c, 0xab};
            for (std::size_t index = 0; index < data.size(); ++index)
                data[index] ^= mask[index % mask.size()];
        }
        return compressed ? Expand(data, size) : std::move(data);
    }
    return {};
}

inline bool ParseGuid(std::string_view value, LegacyInventory::Guid& guid) {
    if (value.size() != 36 || value[8] != '-' || value[13] != '-' || value[18] != '-' || value[23] != '-')
        return false;
    const auto parse = [value](std::size_t offset, std::size_t length, auto& number) {
        const auto* end = value.data() + offset + length;
        const auto result = std::from_chars(value.data() + offset, end, number, 16);
        return result.ec == std::errc{} && result.ptr == end;
    };
    constexpr std::array<std::size_t, 8> offsets{19, 21, 24, 26, 28, 30, 32, 34};
    if (!parse(0, 8, guid.data1) || !parse(9, 4, guid.data2) || !parse(14, 4, guid.data3))
        return false;
    for (std::size_t index = 0; index < offsets.size(); ++index) {
        if (!parse(offsets[index], 2, guid.data4[index]))
            return false;
    }
    return true;
}

inline std::vector<Item> Load(const std::filesystem::path& runtime) {
    using Patch = std::pair<int, std::filesystem::path>;
    std::vector<Patch> packages;
    for (const auto& entry : std::filesystem::directory_iterator(runtime)) {
        if (entry.path().extension() != ".rpkg")
            continue;
        const auto stem = entry.path().stem().string();
        if (!stem.starts_with("chunk0patch"))
            continue;
        int patch = 0;
        const auto number = std::string_view(stem).substr(11);
        const auto result = std::from_chars(number.data(), number.data() + number.size(), patch);
        if (result.ec == std::errc{} && result.ptr == number.data() + number.size())
            packages.emplace_back(patch, entry.path());
    }
    std::sort(packages.begin(), packages.end(), [](const Patch& lhs, const Patch& rhs) {
        return lhs.first > rhs.first;
    });
    packages.emplace_back(-1, runtime / "chunk0.rpkg");
    for (const auto& [priority, path] : packages) {
        auto repo = ReadRepo(path, priority >= 0);
        if (repo.empty())
            continue;
        const auto document = nlohmann::json::parse(repo.begin(), repo.end());
        if (!document.is_array())
            throw std::runtime_error("Il catalogo REPO non contiene una lista");

        std::vector<Item> catalog;
        for (const auto& row : document) {
            if (!row.is_object() || !row.contains("ItemType") || !row.contains("ID_") || !row["ID_"].is_string())
                continue;
            Item item{};
            item.id = row["ID_"].get<std::string>();
            if (!ParseGuid(item.id, item.guid))
                continue;
            const auto& type = row["ItemType"];
            item.type = type.is_string() ? type.get<std::string>() : type.dump();
            for (const auto* field : {"Title", "CommonName", "Name"}) {
                if (row.contains(field) && row[field].is_string() && !(item.title = row[field].get<std::string>()).empty())
                    break;
            }
            if (item.title.empty())
                item.title = item.id;
            catalog.push_back(std::move(item));
        }
        std::sort(catalog.begin(), catalog.end(), [](const Item& lhs, const Item& rhs) {
            return lhs.title != rhs.title ? lhs.title < rhs.title : lhs.id < rhs.id;
        });
        return catalog;
    }
    throw std::runtime_error("Catalogo degli oggetti assente dai pacchetti Runtime");
}
}
