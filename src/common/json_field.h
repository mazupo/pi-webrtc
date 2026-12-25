#ifndef JSON_FIELD_H_
#define JSON_FIELD_H_

#include <string>

#include <nlohmann/json.hpp>

// The field if it is a string, otherwise empty. json::value() throws on another type.
inline std::string StringField(const nlohmann::json &object, const char *name) {
    auto field = object.find(name);
    return field != object.end() && field->is_string() ? field->get<std::string>() : "";
}

#endif // JSON_FIELD_H_
