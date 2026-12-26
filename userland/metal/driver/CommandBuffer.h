// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once
#import "Queue.h"
#import "Submissions.h"

#include <memory>
#include <pthread.h>
#include <vector>

NS_ASSUME_NONNULL_BEGIN

class Draws;
class RenderPass;
struct PassPart;
struct PendingPass;

@interface AdrenoCommandBuffer : _MTLCommandBuffer <MTLCommandBufferSPI, AdrenoWork> {
@public
    std::unique_ptr<Recording> _recording;
    std::unique_ptr<PendingPass> _pendingPass;         // MUYU intra-CB render pass merging
    std::unique_ptr<Draws> _pooledDraws;               // Z56: reused across passes in a CB (skips 7.7 KiB alloc/zero)
    pthread_t _Nullable _waiter;                       // who commits this and does not go on before it is scheduled
}
- (instancetype)initWithQueue:(AdrenoQueue *)queue device:(AdrenoDevice *)device retainedReferences:(BOOL)retained;
// Whether its scheduled handlers may run on this thread: a client's may want a lock that whoever commits holds.
- (bool)mayHandleHere;
- (void)submitPass:(std::unique_ptr<RenderPass>)pass parts:(std::vector<std::unique_ptr<PassPart>>)parts;
- (void)flushPendingPass;
@end

NS_ASSUME_NONNULL_END
