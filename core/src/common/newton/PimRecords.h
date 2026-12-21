#ifndef FROND_NEWTON_PIM_RECORDS_H
#define FROND_NEWTON_PIM_RECORDS_H

#include "Nsof.h"
#include "sync/PimRecord.h"

namespace frondNewton {
inline constexpr char rawKey[] = "newton.soupFrame";
inline constexpr char soupKey[] = "newton.soup";

using frondSync::PimKind;

struct Soup {
    std::string name;
    PimKind kind;
    bool allDay{}, repeat{}, legacy{};
};

std::optional<Soup> soupFor(const std::string& name);
bool decode(const Soup& soup, const Bytes& raw, frondSync::PimRecord& out);
Bytes encode(const Soup& soup, const frondSync::PimRecord& record, const Bytes* base = nullptr, int guestTime = 0);
bool selectedFor(const Soup& soup, const frondSync::PimRecord& record);
std::vector<std::string> conduitFields(frondSync::PimKind kind);
Nsof::Id symbol(Nsof& graph, const std::string& text);
Nsof::Id integer(Nsof& graph, int value);
Nsof::Id container(Nsof& graph, Nsof::Kind kind);
Nsof::Id boolean(Nsof& graph, bool value);
void set(Nsof& graph, Nsof::Id frame, const char* key, Nsof::Id value);
void remove(Nsof& graph, Nsof::Id frame, const char* key);
}

#endif
