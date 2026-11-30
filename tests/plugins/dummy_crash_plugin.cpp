#include <clap/clap.h>

#include <csignal>

namespace {

bool crash_entry_init(const char* /*plugin_path*/) noexcept {
    // The default action must run, so that the host sees a signal: AddressSanitizer would otherwise
    // catch it and exit normally.
    (void)std::signal(SIGSEGV, SIG_DFL);
    (void)std::raise(SIGSEGV);
    return false;
}

void crash_entry_deinit() noexcept {}

const void* crash_entry_get_factory(const char* /*factory_id*/) noexcept {
    return nullptr;
}

} // namespace

extern "C" CLAP_EXPORT const clap_plugin_entry_t clap_entry = {
    .clap_version = CLAP_VERSION,
    .init         = crash_entry_init,
    .deinit       = crash_entry_deinit,
    .get_factory  = crash_entry_get_factory,
};
