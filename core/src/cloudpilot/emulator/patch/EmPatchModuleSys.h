#ifndef _EM_PATCH_MODULE_SYS_H_
#define _EM_PATCH_MODULE_SYS_H_

#include "EmPatchModule.h"

class EmPatchModuleSys : public EmPatchModule {
   public:
    EmPatchModuleSys();
    // Patches only some machines need, set again for each session's device.
    void SetDevicePatches(bool springboard);
};

#endif  // _EM_PATCH_MODULE_SYS_H_
