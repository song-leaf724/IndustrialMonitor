#include "industrial/core/config_loader.h"

#include <QByteArray>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonParseError>
#include <QString>

#include <cmath>
#include <limits>
#include <set>
#include <utility>

namespace industrial::core {
namespace {

bool readNonEmptyString(const QJsonObject& obj, const char* key, std::string& out) {
    const auto it = obj.find(QLatin1String(key));
    if (it == obj.end() || !it->isString()) {
        return false;
    }
    const QString s = it->toString().trimmed();
    if (s.isEmpty()) {
        return false;
    }
    out = s.toUtf8().toStdString();
    return true;
}

bool readOptionalString(const QJsonObject& obj, const char* key, std::string& out) {
    const auto it = obj.find(QLatin1String(key));
    if (it == obj.end()) {
        out.clear();
        return true;
    }
    if (!it->isString()) {
        return false;
    }
    out = it->toString().trimmed().toUtf8().toStdString();
    return true;
}

bool readBoundedInt(const QJsonObject& obj, const char* key, std::int64_t min_val, std::int64_t max_val, std::int64_t& out) {
    const auto it = obj.find(QLatin1String(key));
    if (it == obj.end() || !it->isDouble()) {
        return false;
    }
    const double d = it->toDouble();
    if (!std::isfinite(d) || std::floor(d) != d) {
        return false;
    }
    if (d < static_cast<double>(min_val) || d > static_cast<double>(max_val)) {
        return false;
    }
    out = static_cast<std::int64_t>(d);
    return true;
}

bool parseRegisterDataType(const std::string& s, RegisterDataType& out) {
    if (s == "int16") {
        out = RegisterDataType::Int16;
        return true;
    }
    if (s == "uint16") {
        out = RegisterDataType::UInt16;
        return true;
    }
    return false;
}

} // namespace

Result<SystemConfig> loadConfigFromJson(std::string_view json_utf8) {
    QJsonParseError parse_error{};
    const QByteArray bytes(json_utf8.data(), static_cast<qsizetype>(json_utf8.size()));
    const QJsonDocument doc = QJsonDocument::fromJson(bytes, &parse_error);
    if (parse_error.error != QJsonParseError::NoError) {
        return Result<SystemConfig>::failure(
            "Invalid JSON: " + parse_error.errorString().toUtf8().toStdString());
    }
    if (!doc.isObject()) {
        return Result<SystemConfig>::failure("Root JSON value must be an object");
    }

    const QJsonObject root = doc.object();
    if (!root.contains(QLatin1String("devices")) || !root.value(QLatin1String("devices")).isArray()) {
        return Result<SystemConfig>::failure("Missing or invalid 'devices' array");
    }
    if (!root.contains(QLatin1String("points")) || !root.value(QLatin1String("points")).isArray()) {
        return Result<SystemConfig>::failure("Missing or invalid 'points' array");
    }

    const QJsonArray devices_arr = root.value(QLatin1String("devices")).toArray();
    const QJsonArray points_arr = root.value(QLatin1String("points")).toArray();
    if (devices_arr.isEmpty()) {
        return Result<SystemConfig>::failure("'devices' array must not be empty");
    }

    SystemConfig config;
    std::set<std::string> device_ids;
    std::set<std::string> point_ids;
    std::set<std::pair<std::string, std::uint16_t>> device_offsets;

    for (qsizetype i = 0; i < devices_arr.size(); ++i) {
        if (!devices_arr.at(i).isObject()) {
            return Result<SystemConfig>::failure("Device entry at index " + std::to_string(i) + " must be an object");
        }
        const QJsonObject d_obj = devices_arr.at(i).toObject();
        DeviceConfig dev;
        if (d_obj.contains("protocol")) {
            if (!readNonEmptyString(d_obj, "protocol", dev.protocol) ||
                (dev.protocol != "node" && dev.protocol != "modbus")) {
                return Result<SystemConfig>::failure("Expected protocol 'node' or 'modbus'");
            }
        }

        if (!readNonEmptyString(d_obj, "device_id", dev.device_id)) {
            return Result<SystemConfig>::failure("Device missing valid 'device_id'");
        }
        if (!device_ids.insert(dev.device_id).second) {
            return Result<SystemConfig>::failure("Duplicate device_id: " + dev.device_id);
        }
        if (!readOptionalString(d_obj, "name", dev.name)) {
            return Result<SystemConfig>::failure("Invalid 'name' for device: " + dev.device_id);
        }
        if (dev.name.empty()) {
            dev.name = dev.device_id;
        }
        if (!readNonEmptyString(d_obj, "host", dev.host)) {
            return Result<SystemConfig>::failure("Device missing valid 'host': " + dev.device_id);
        }

        std::int64_t port = 0;
        if (!readBoundedInt(d_obj, "port", 1, 65535, port)) {
            return Result<SystemConfig>::failure("Device has invalid 'port' (expected 1..65535): " + dev.device_id);
        }
        dev.port = static_cast<std::uint16_t>(port);

        std::int64_t unit_id = 1;
        if (dev.protocol == "modbus" && !readBoundedInt(d_obj, "unit_id", 1, 247, unit_id)) {
            return Result<SystemConfig>::failure("Device has invalid 'unit_id' (expected 1..247): " + dev.device_id);
        }
        dev.unit_id = static_cast<std::uint8_t>(unit_id);

        std::int64_t poll_ms = 0;
        if (!readBoundedInt(d_obj, "poll_ms", 20, 60000, poll_ms)) {
            return Result<SystemConfig>::failure("Device has invalid 'poll_ms' (expected 20..60000): " + dev.device_id);
        }
        dev.poll_ms = static_cast<std::int32_t>(poll_ms);

        config.devices.push_back(std::move(dev));
    }

    for (qsizetype i = 0; i < points_arr.size(); ++i) {
        if (!points_arr.at(i).isObject()) {
            return Result<SystemConfig>::failure("Point entry at index " + std::to_string(i) + " must be an object");
        }
        const QJsonObject p_obj = points_arr.at(i).toObject();
        PointConfig pt;

        if (!readNonEmptyString(p_obj, "point_id", pt.point_id)) {
            return Result<SystemConfig>::failure("Point missing valid 'point_id'");
        }
        if (!point_ids.insert(pt.point_id).second) {
            return Result<SystemConfig>::failure("Duplicate point_id: " + pt.point_id);
        }
        if (!readNonEmptyString(p_obj, "device_id", pt.device_id)) {
            return Result<SystemConfig>::failure("Point missing valid 'device_id': " + pt.point_id);
        }
        if (device_ids.find(pt.device_id) == device_ids.end()) {
            return Result<SystemConfig>::failure("Point references unknown device_id '" + pt.device_id + "': " + pt.point_id);
        }
        if (!readNonEmptyString(p_obj, "code", pt.code)) {
            return Result<SystemConfig>::failure("Point missing valid 'code': " + pt.point_id);
        }
        if (!readOptionalString(p_obj, "name", pt.name)) {
            return Result<SystemConfig>::failure("Invalid 'name' for point: " + pt.point_id);
        }
        if (pt.name.empty()) {
            pt.name = pt.code;
        }
        if (!readOptionalString(p_obj, "unit", pt.unit)) {
            return Result<SystemConfig>::failure("Invalid 'unit' for point: " + pt.point_id);
        }

        std::int64_t offset = 0;
        if (!readBoundedInt(p_obj, "offset", 0, 65535, offset)) {
            return Result<SystemConfig>::failure("Point has invalid 'offset' (expected 0..65535): " + pt.point_id);
        }
        pt.offset = static_cast<std::uint16_t>(offset);
        if (!device_offsets.insert({pt.device_id, pt.offset}).second) {
            return Result<SystemConfig>::failure(
                "Duplicate register offset " + std::to_string(pt.offset) + " on device " + pt.device_id);
        }

        std::string type_str;
        if (!readNonEmptyString(p_obj, "type", type_str) || !parseRegisterDataType(type_str, pt.type)) {
            return Result<SystemConfig>::failure("Point has invalid 'type' (expected int16/uint16): " + pt.point_id);
        }

        const auto scale_it = p_obj.find(QLatin1String("scale"));
        if (scale_it == p_obj.end() || !scale_it->isDouble()) {
            return Result<SystemConfig>::failure("Point missing valid numeric 'scale': " + pt.point_id);
        }
        pt.scale = scale_it->toDouble();
        if (!std::isfinite(pt.scale) || pt.scale <= 0.0) {
            return Result<SystemConfig>::failure("Point 'scale' must be finite and > 0: " + pt.point_id);
        }

        config.points.push_back(std::move(pt));
    }

    for (const auto& dev : config.devices) {
        const auto it = device_offsets.lower_bound({dev.device_id, 0});
        const bool has_points = it != device_offsets.end() && it->first == dev.device_id;
        if (has_points != (dev.protocol == "modbus")) {
            return Result<SystemConfig>::failure("Only Modbus devices require a register map: " + dev.device_id);
        }
    }
    return Result<SystemConfig>::success(std::move(config));
}

Result<SystemConfig> loadConfigFromFile(const std::string& file_path) {
    QFile file(QString::fromUtf8(file_path.c_str(), static_cast<qsizetype>(file_path.size())));
    if (!file.open(QIODevice::ReadOnly)) {
        return Result<SystemConfig>::failure(
            "Failed to open config file '" + file_path + "': " + file.errorString().toUtf8().toStdString());
    }
    const QByteArray content = file.readAll();
    return loadConfigFromJson(std::string_view(content.constData(), static_cast<std::size_t>(content.size())));
}

} // namespace industrial::core
