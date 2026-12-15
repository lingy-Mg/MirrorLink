#include "Core.h"
#include <algorithm>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <mutex>

namespace core {
static bool Linked(RememberedDevice const &record, Device const &device) {
    return std::any_of(record.links.begin(), record.links.end(), [&](auto const &link) {
        return link == device.id || (!device.endpoint.empty() && link == device.endpoint);
    });
}
static bool SameModel(Device const &a, Device const &b) {
    return a.model.empty() || b.model.empty() || a.model == b.model;
}
static auto Find(DeviceHistory const &history, Device const &device) {
    return std::find_if(history.items.begin(), history.items.end(), [&](auto const &record) {
        if (!device.serial.empty())
            return device.serial == record.info.serial;
        return Linked(record, device) && SameModel(record.info, device);
    });
}
void DeviceHistory::Apply(Device &device) const {
    auto found = Find(*this, device);
    if (found == items.end())
        return;
    auto const &info = found->info;
    device.alias = info.alias;
    if (device.model.empty()) {
        device.name = info.name;
        device.model = info.model;
        device.category = info.category;
        device.modelNote = info.modelNote;
    }
    device.remembered = device.state != L"device";
}
bool DeviceHistory::Contains(Device const &device) const {
    return Find(*this, device) != items.end();
}
bool DeviceHistory::Remember(Device const &device) {
    if (device.id.empty())
        return false;
    auto found = Find(*this, device);
    bool existed = found != items.end();
    RememberedDevice record;
    if (found != items.end()) {
        record = *found;
        items.erase(items.begin() + (found - items.cbegin()));
    } else {
        // Migrate a note made before hardware identity was available, but never
        // transfer another identified device's note just because an IP was reused.
        auto provisional = std::find_if(items.begin(), items.end(), [&](auto const &r) {
            return r.info.serial.empty() && Linked(r, device) && SameModel(r.info, device);
        });
        if (provisional != items.end()) {
            record = *provisional;
            items.erase(provisional);
        }
    }
    auto old = record.info;
    auto oldLinks = record.links;
    record.info = device;
    record.info.alias = old.alias.empty() ? device.alias : old.alias;
    if (record.info.serial.empty())
        record.info.serial = old.serial;
    if (record.info.model.empty()) {
        record.info.name = old.name.empty() ? device.name : old.name;
        record.info.model = old.model;
        record.info.category = old.category;
        record.info.modelNote = old.modelNote;
    }
    for (auto const &link : {device.id, device.endpoint}) {
        if (link.empty())
            continue;
        // A transport address has one most recently verified owner.
        for (auto &other : items)
            std::erase(other.links, link);
        if (std::find(record.links.begin(), record.links.end(), link) == record.links.end())
            record.links.insert(record.links.begin(), link);
    }
    if (record.links.size() > 32)
        record.links.resize(32);
    bool changed = old.serial != record.info.serial || old.name != record.info.name ||
                   old.model != record.info.model || old.category != record.info.category ||
                   old.modelNote != record.info.modelNote || old.alias != record.info.alias ||
                   !existed || oldLinks != record.links;
    items.insert(items.begin(), std::move(record));
    if (items.size() > 256)
        items.resize(256);
    return changed;
}
void DeviceHistory::Rename(Device const &device, std::wstring const &alias) {
    Remember(device);
    auto found = Find(*this, device);
    if (found != items.end())
        items[found - items.cbegin()].info.alias = alias;
}
DeviceHistory LoadDeviceHistory(std::wstring const &file) {
    DeviceHistory history;
    std::ifstream input(std::filesystem::path(file.empty() ? DataDir() + L"\\devices.dat" : file),
                        std::ios::binary);
    std::string magic;
    size_t count = 0;
    if (!(input >> magic >> count) || magic != "MirrorLinkDevices1" || count > 256)
        return history;
    auto read = [&](std::wstring &value) {
        std::string bytes;
        if (!(input >> std::quoted(bytes)) || bytes.size() > 16384)
            return false;
        value = Utf8(bytes);
        return true;
    };
    for (size_t i = 0; i < count; ++i) {
        RememberedDevice record;
        auto &d = record.info;
        if (!read(d.serial) || !read(d.name) || !read(d.model) || !read(d.category) ||
            !read(d.modelNote) || !read(d.alias))
            return {};
        size_t links = 0;
        if (!(input >> links) || links > 32)
            return {};
        for (size_t j = 0; j < links; ++j) {
            std::wstring link;
            if (!read(link))
                return {};
            record.links.push_back(link);
        }
        history.items.push_back(std::move(record));
    }
    return history;
}
bool SaveDeviceHistory(DeviceHistory const &history, std::wstring const &file) {
    static std::mutex mutex;
    std::lock_guard guard(mutex);
    auto path = file.empty() ? DataDir() + L"\\devices.dat" : file;
    auto temporary = path + L".tmp";
    std::ofstream output(std::filesystem::path(temporary), std::ios::binary | std::ios::trunc);
    output << "MirrorLinkDevices1 " << history.items.size() << '\n';
    for (auto const &record : history.items) {
        auto const &d = record.info;
        for (auto const &value : {d.serial, d.name, d.model, d.category, d.modelNote, d.alias})
            output << std::quoted(Utf8(value)) << ' ';
        output << record.links.size() << ' ';
        for (auto const &link : record.links)
            output << std::quoted(Utf8(link)) << ' ';
        output << '\n';
    }
    output.flush();
    bool good = output.good();
    output.close();
    return good && MoveFileExW(temporary.c_str(), path.c_str(),
                               MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH);
}
} // namespace core
