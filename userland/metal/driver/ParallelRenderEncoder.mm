// SPDX-License-Identifier: BSD-2-Clause-Patent
#import "ParallelRenderEncoder.h"
#import "RenderEncoder.h"

#include <memory>

@implementation AdrenoParallelRenderEncoder {
    AdrenoCommandBuffer *__unsafe_unretained _owner;
    std::unique_ptr<RenderPass> _pass;
    std::vector<std::unique_ptr<PassPart>> _parts;
}

- (instancetype)initWithCommandBuffer:(AdrenoCommandBuffer *)commandBuffer renderPassDescriptor:(MTLRenderPassDescriptor *)descriptor {
    if (!(self = [super initWithCommandBuffer:commandBuffer renderPassDescriptor:descriptor])) return nil;
    _owner = commandBuffer;
    _pass = std::make_unique<RenderPass>();
    NSString *problem = nil;
    if (!_pass->make(descriptor, &problem))
        [commandBuffer fail:[@"parallelRenderCommandEncoderWithDescriptor: " stringByAppendingString:problem]];
    return self;
}

- (id<MTLRenderCommandEncoder>)renderCommandEncoder {
    PassPart *part;
    @synchronized(self) { part = _parts.emplace_back(std::make_unique<PassPart>()).get(); }
    return [[AdrenoRenderEncoder alloc] initWithCommandBuffer:_owner pass:_pass.get() part:part];
}

- (void)setColorStoreAction:(MTLStoreAction)action atIndex:(NSUInteger)index {
    if (index < 8) _pass->setStoreAction(action, unsigned(index));
}
- (void)setDepthStoreAction:(MTLStoreAction)action { _pass->setDepthStoreAction(action); }
- (void)setStencilStoreAction:(MTLStoreAction)action { _pass->setStencilStoreAction(action); }
- (void)barrierAfterQueueStages:(MTLStages)after beforeStages:(MTLStages)before {
    [_owner flushPendingPass];
    _owner->_hazards.wait(everyUnit, everyUnit);
}
- (void)insertSplit {}
- (BOOL)separateCommits { return NO; }
- (void)setSeparateCommits:(BOOL)separate {}

- (void)endEncoding {
    if (!_owner->_failure && _pass) [_owner submitPass:std::move(_pass) parts:std::move(_parts)];
    _parts.clear();
    _pass.reset();
    [super endEncoding];
}

@end
