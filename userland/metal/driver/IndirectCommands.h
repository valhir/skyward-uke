// SPDX-License-Identifier: BSD-2-Clause-Patent
// Indirect command buffers. Commands are recorded as calls on Draws / Dispatches so they execute identically on both Metal 3 and Metal 4
// encoders on A735 without A8XX-only GPU PM4 packets.
#pragma once
#import "Device.h"

#include <functional>
#include <map>
#include <vector>

NS_ASSUME_NONNULL_BEGIN

class Draws;
class Dispatches;

template <typename Target> struct IndirectCommand {
    using Call = std::function<void(Target &)>;
    std::map<uint32_t, Call> state;                    // one call for each thing that can be set
    Call run;                                          // the draw or dispatch
    bool barrier;                                      // it waits for the commands before it
};

@interface AdrenoIndirectCommands : _MTLResource <MTLIndirectCommandBuffer> {
@public
    std::vector<IndirectCommand<Draws>> _render;
    std::vector<IndirectCommand<Dispatches>> _compute;
    NSString *_Nullable _refused;                      // a method that has no such call
}
- (instancetype)initWithDevice:(AdrenoDevice *)device
                    descriptor:(MTLIndirectCommandBufferDescriptor *)descriptor
                         count:(NSUInteger)count
                       options:(MTLResourceOptions)options;
- (bool)executeRange:(NSRange)range withDraws:(Draws &)draws;
- (bool)executeRange:(NSRange)range withDispatches:(Dispatches &)dispatches;
- (void)copyRange:(NSRange)range to:(AdrenoIndirectCommands *)other at:(NSUInteger)index;
@end

NS_ASSUME_NONNULL_END
