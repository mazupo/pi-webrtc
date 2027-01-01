#ifndef SIGNALING_JSON_FIELD_H_
#define SIGNALING_JSON_FIELD_H_

#include <string>

#include <nlohmann/json.hpp>

// The field if it is a string, otherwise empty. json::value() throws on another type.
inline std::string StringField(const nlohmann::json &object, const char *name) {
    auto field = object.find(name);
    return field != object.end() && field->is_string() ? field->get<std::string>() : "";
}

// The field if it is a number, otherwise 0.
inline int IntField(const nlohmann::json &object, const char *name) {
    auto field = object.find(name);
    return field != object.end() && field->is_number() ? field->get<int>() : 0;
}

#endif // SIGNALING_JSON_FIELD_H_
