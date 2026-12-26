// SPDX-License-Identifier: BSL-1.0
#include "broker_link.h"

#include <mach/mach_vm.h>
#include <unistd.h>

#include <utility>

namespace vspk {
namespace {

constexpr std::uint32_t kTimeoutMs = 2000;
constexpr int kAttempts = 3;

bool passes(std::int32_t status) {
    return status == KERN_RESOURCE_SHORTAGE || status == KERN_OPERATION_TIMED_OUT ||
           status == MIG_SERVER_DIED;
}

}  // namespace

std::int32_t attach_to_broker(const std::string &service, std::uint32_t role,
                              vspk_attachment *out) {
    std::int32_t status = 0;
    for (int i = 0; i < kAttempts; i++) {
        if (i > 0) usleep(200000);
        status = vspk_client_attach(service.c_str(), role, kTimeoutMs, out);
        if (!passes(status)) break;
    }
    return status;
}

vspk_result attach_result(std::int32_t status) {
    switch (status) {
    case 0: return VSPK_OK;
    case VSPK_REFUSED_BUSY: return VSPK_ERROR_BUSY;
    case VSPK_REFUSED_ROLE:
    case VSPK_REFUSED_VERSION:
    case VSPK_REFUSED_CODE:
    case VSPK_REFUSED_NO_REQUIREMENT: return VSPK_ERROR_REFUSED;
    default: return VSPK_ERROR_NO_BROKER;
    }
}

SharedMemory::SharedMemory(vspk_attachment *attachment)
    : shared_(attachment->shared), size_(attachment->size) {
    attachment->shared = nullptr;
    attachment->size = 0;
}
SharedMemory::~SharedMemory() {
    mach_vm_deallocate(mach_task_self(), reinterpret_cast<mach_vm_address_t>(shared_), size_);
}

BrokerLink::BrokerLink(std::string service, dispatch_queue_t queue,
                       std::function<void(bool)> on_event)
    : service_(std::move(service)), queue_(queue), on_event_(std::move(on_event)),
      port_queue_(dispatch_queue_create("io.github.jederneim.vspk.port", nullptr)),
      cancelled_(dispatch_semaphore_create(0)) {}

BrokerLink::~BrokerLink() {
    detach();
    dispatch_release(cancelled_);
    dispatch_release(port_queue_);
}

std::int32_t BrokerLink::attach() {
    detach();
    auto attachment = std::make_shared<vspk_attachment>();
    const std::int32_t status =
        attach_to_broker(service_, VSPK_ROLE_ROUTER, attachment.get());
    if (status != 0) return status;
    memory_ = std::make_shared<SharedMemory>(attachment.get());
    attachment_ = std::move(attachment);

    source_ = dispatch_source_create(DISPATCH_SOURCE_TYPE_MACH_RECV, attachment_->port, 0,
                                     port_queue_);
    // The source's handler ends before detach() goes on, so a copy of the ports is enough.
    const vspk_attachment ports = *attachment_;
    const std::weak_ptr<vspk_attachment> weak = attachment_;
    const dispatch_queue_t queue = queue_;
    dispatch_source_set_event_handler(source_, ^{
      const vspk_client_event event = vspk_client_wait(&ports, 0);
      if (event == VSPK_EVENT_NONE) return;
      dispatch_async(queue, ^{
        if (!weak.expired()) on_event_(event != VSPK_EVENT_NOTIFY);
      });
    });
    const dispatch_semaphore_t cancelled = cancelled_;
    dispatch_source_set_cancel_handler(source_, ^{
      dispatch_semaphore_signal(cancelled);
    });
    dispatch_resume(source_);
    return 0;
}

void BrokerLink::detach() {
    if (!attachment_) return;
    dispatch_source_cancel(source_);
    dispatch_semaphore_wait(cancelled_, DISPATCH_TIME_FOREVER);
    dispatch_release(source_);
    source_ = nullptr;
    vspk_client_detach(attachment_.get());
    attachment_.reset();
    memory_.reset();
}

bool BrokerLink::notify() {
    // Any other failure means that the broker has gone, and that the event is on its way.
    return !attachment_ || vspk_client_notify(attachment_.get()) != MACH_SEND_TIMED_OUT;
}

}  // namespace vspk
