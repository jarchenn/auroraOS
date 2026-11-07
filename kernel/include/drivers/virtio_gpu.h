#ifndef AURORA_VIRTIO_GPU_H
#define AURORA_VIRTIO_GPU_H
/* 1.6: virtio-gpu (2D) over the modern virtio-pci transport, for
 * multiple displays in QEMU (D-1.6-8). Each scan-out gets a host resource
 * backed by guest memory; presenting copies damaged pixels into the
 * backing, then TRANSFER_TO_HOST_2D and RESOURCE_FLUSH. Commands are
 * synchronous on the control queue with a 1 s timeout; a timeout or an
 * error response takes the device offline (presents are then dropped). */
#include "types.h"

struct shm_obj;

#define VGPU_MAX_OUTPUTS 4

struct vgpu_output {
    int32_t x, y, w, h;   /* screen coordinates (outputs side by side) */
    bool enabled;         /* reported connected by the host */
};

bool virtio_gpu_init(void);
bool virtio_gpu_present_ok(void);   /* initialized and not failed */
int virtio_gpu_outputs(struct vgpu_output *out, int max);
void virtio_gpu_bounds(uint32_t *w, uint32_t *h);
/* Copies rectangle r (screen coordinates) of the attached buffer (stride
 * in pixels) to every output it touches. */
void virtio_gpu_present(struct shm_obj *buf, uint32_t stride, uint32_t bw, uint32_t bh, int32_t x, int32_t y,
                        int32_t w, int32_t h);
uint64_t virtio_gpu_commands(void);

#endif
