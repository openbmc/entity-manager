#include "record_probe.hpp"

#include "perform_probe.hpp"
#include "perform_scan.hpp"

namespace record_probe
{

bool recordPasses(const RecordProbe& recordProbe, const Context& context)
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
