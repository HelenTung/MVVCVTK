#pragma once

class AbstractVisualStrategy;

namespace RenderInternal {
// Called on the owner thread after a stopping view detaches its props.
void RetireIsoMapperInput(AbstractVisualStrategy& strategy);
}
