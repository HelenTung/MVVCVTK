#pragma once

// Source-only pimpl layout target for ImageScalarStorage. The concrete state is
// defined in B2; B1 reserves the internal name and header.
namespace DataInternal {

struct ImageScalarStorageImpl;

} // namespace DataInternal
