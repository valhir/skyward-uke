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

@interface AdrenoCommandBuffer : _MTLCommandBuffer <MTLCommandBufferSPI, AdrenoWork> {
@public
    std::unique_ptr<Recording> _recording;
    std::unique_ptr<RenderPass> _pendingPass;          // Z57: inline pending pass state (no PendingPass heap alloc)
    std::vector<std::unique_ptr<PassPart>> _pendingParts;
    std::vector<std::unique_ptr<RenderPass>> _freePasses;
    std::vector<std::unique_ptr<PassPart>> _freeParts; // Z57: keeps HazardTable _index/_entries capacities warm
    std::unique_ptr<Draws> _pooledDraws;               // Z56: reused across passes in a CB (skips 7.7 KiB alloc/zero)
    pthread_t _Nullable _waiter;                       // who commits this and does not go on before it is scheduled
}
- (instancetype)initWithQueue:(AdrenoQueue *)queue device:(AdrenoDevice *)device retainedReferences:(BOOL)retained;
// Whether its scheduled handlers may run on this thread: a client's may want a lock that whoever commits holds.
- (bool)mayHandleHere;
- (std::unique_ptr<RenderPass>)takePass;
- (std::unique_ptr<PassPart>)takePart;
- (void)returnPass:(std::unique_ptr<RenderPass>)pass;
- (void)returnPart:(std::unique_ptr<PassPart>)part;
- (void)submitPass:(std::unique_ptr<RenderPass>)pass part:(std::unique_ptr<PassPart>)part;
- (void)flushPendingPass;
@end

NS_ASSUME_NONNULL_END
