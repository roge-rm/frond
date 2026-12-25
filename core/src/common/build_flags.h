#pragma once
// packaging/check-asserts.py looks for this text in the built runners.
#ifdef NDEBUG
__attribute__((used)) static const char frondCoreAsserts[] = "frond-core-asserts=off";
#else
__attribute__((used)) static const char frondCoreAsserts[] = "frond-core-asserts=on";
#endif
