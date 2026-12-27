#include "app/update/handover.h"

#include "app/install/installer.h"

namespace om::update {

int handOver(const Handover& h) {
    using om::install::ExitCode;
    const int result = h.install();
    const bool installed = result == int(ExitCode::Ok) || result == int(ExitCode::AudioNotRestarted);
    if (!installed && h.oldWindowOpen()) return result;
    if (result != int(ExitCode::Ok) && result != int(ExitCode::Cancelled)) h.tell(result);
    h.openInstalled();
    return result;
}

}  // namespace om::update
