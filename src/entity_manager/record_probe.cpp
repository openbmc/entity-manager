#include "record_probe.hpp"

#include "../dbus_util.hpp"
#include "perform_probe.hpp"
#include "perform_scan.hpp"

#include <flat_set>
#include <string>

namespace record_probe
{

bool validRecordNames(const EMConfig& config)
{
    std::flat_set<std::string> names;
    for (const ExposesRecord& record : config.exposesRecords)
    {
        if (record.deleted())
        {
            continue;
        }
        const std::string* name = record.name();
        if (name == nullptr || name->empty() ||
            !names.insert(dbus_util::sanitizeForDBusPathSegment(*name)).second)
        {
            return false;
        }
    }
    return true;
}

bool recordPasses(const ConfigProbe& recordProbe, const Context& context)
{
    if (!recordProbe.probeAst)
    {
        return false;
    }
    scan::FoundDevices devices;
    return probe::detail::doProbe(*recordProbe.probeAst,
                                  context.dbusProbeObjects, context.foundNames,
                                  devices);
}

} // namespace record_probe
