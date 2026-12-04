#include "discovery.h"

#include <windows.h>

#include <algorithm>
#include <condition_variable>
#include <mutex>

#include <windns.h>

#include "lanrd/constants.h"

#include "utf.h"
#include "win_util.h"

namespace lanrd::host {

namespace {

constexpr std::chrono::seconds kRegisterWait{3};

// DNS labels hold letters, digits and hyphens; anything else in a computer name becomes '-'.
std::wstring dnsLabel(const std::wstring& name) {
    std::wstring label;
    for (const wchar_t c : name) {
        const bool ok = (c >= L'a' && c <= L'z') || (c >= L'A' && c <= L'Z') ||
                        (c >= L'0' && c <= L'9') || c == L'-';
        label.push_back(ok ? c : L'-');
    }
    if (label.empty() || label.size() > 63) {
        label = label.empty() ? L"lanrd-host" : label.substr(0, 63);
    }
    return label;
}

}  // namespace

ServiceAnnouncement makeAnnouncement(const pairing::HostId& hostId, std::uint16_t controlPort,
                                     const std::wstring& computerName) {
    const std::wstring id = fromUtf8(pairing::hostIdHex(hostId));
    ServiceAnnouncement s;
    s.instance = L"lanrd-" + id + L"._lanrd._tcp.local";
    s.host = dnsLabel(computerName) + L".local";
    s.port = controlPort;
    s.txt = {{L"id", id}, {L"v", std::to_wstring(static_cast<unsigned>(kProtocolVersion))}};
    return s;
}

std::wstring localComputerName() {
    wchar_t buffer[256] = {};
    DWORD size = static_cast<DWORD>(std::size(buffer));
    if (::GetComputerNameExW(ComputerNameDnsHostname, buffer, &size) && size > 0) {
        return std::wstring(buffer, size);
    }
    return L"lanrd-host";
}

// --- Windows DNS-SD ---

struct WinDnsSd::Impl {
    std::mutex mutex;
    std::condition_variable done;
    bool completed = false;
    DWORD status = ERROR_SUCCESS;
    PDNS_SERVICE_INSTANCE instance = nullptr;
    DNS_SERVICE_REGISTER_REQUEST request{};
    bool registered = false;

    static VOID WINAPI onComplete(DWORD status, PVOID context, PDNS_SERVICE_INSTANCE) {
        auto* self = static_cast<Impl*>(context);
        {
            std::lock_guard lock(self->mutex);
            self->status = status;
            self->completed = true;
        }
        self->done.notify_all();
    }

    bool waitFor(DWORD pending) {
        if (pending != DNS_REQUEST_PENDING) {
            status = pending;
            return pending == ERROR_SUCCESS;
        }
        std::unique_lock lock(mutex);
        if (!done.wait_for(lock, kRegisterWait, [this] { return completed; })) {
            status = ERROR_TIMEOUT;
            return false;
        }
        return status == ERROR_SUCCESS;
    }
};

WinDnsSd::WinDnsSd() : impl_(std::make_unique<Impl>()) {}

WinDnsSd::~WinDnsSd() {
    unregisterService();
}

bool WinDnsSd::registerService(const ServiceAnnouncement& service, std::wstring& error) {
    unregisterService();
    std::vector<PCWSTR> keys;
    std::vector<PCWSTR> values;
    for (const auto& [k, v] : service.txt) {
        keys.push_back(k.c_str());
        values.push_back(v.c_str());
    }
    impl_->instance = ::DnsServiceConstructInstance(
        service.instance.c_str(), service.host.c_str(), nullptr, nullptr, service.port, 0, 0,
        static_cast<DWORD>(keys.size()), keys.data(), values.data());
    if (impl_->instance == nullptr) {
        error = L"DnsServiceConstructInstance failed";
        return false;
    }
    impl_->completed = false;
    impl_->request = DNS_SERVICE_REGISTER_REQUEST{};
    impl_->request.Version = DNS_QUERY_REQUEST_VERSION1;
    impl_->request.InterfaceIndex = 0;  // Every interface.
    impl_->request.pServiceInstance = impl_->instance;
    impl_->request.pRegisterCompletionCallback = &Impl::onComplete;
    impl_->request.pQueryContext = impl_.get();
    if (!impl_->waitFor(::DnsServiceRegister(&impl_->request, nullptr))) {
        error = L"DnsServiceRegister failed (error " + std::to_wstring(impl_->status) + L")";
        ::DnsServiceFreeInstance(impl_->instance);
        impl_->instance = nullptr;
        return false;
    }
    impl_->registered = true;
    return true;
}

void WinDnsSd::unregisterService() {
    if (impl_->registered) {
        impl_->completed = false;
        impl_->waitFor(::DnsServiceDeRegister(&impl_->request, nullptr));
        impl_->registered = false;
    }
    if (impl_->instance != nullptr) {
        ::DnsServiceFreeInstance(impl_->instance);
        impl_->instance = nullptr;
    }
}

// --- Discovery ---

Discovery::Discovery(DnsSdApi& api, const pairing::HostId& hostId, std::uint16_t controlPort,
                     const std::wstring& computerName)
    : api_(api), service_(makeAnnouncement(hostId, controlPort, computerName)) {}

Discovery::~Discovery() {
    if (registered_) {
        api_.unregisterService();
    }
}

bool Discovery::start(std::wstring& error) {
    registered_ = api_.registerService(service_, error);
    return registered_;
}

}  // namespace lanrd::host
