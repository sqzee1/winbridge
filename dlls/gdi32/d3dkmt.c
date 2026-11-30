/* d3dkmt.c - the D3DKMT* kernel-mode thunks (phase 8b). On Windows they talk
 * to the display miniport; DXVK calls them only to share resources, keyed
 * mutexes and fences between processes and devices, and to read the
 * adapter's LUID. There is no kernel display driver here: all of them fail
 * with STATUS_NOT_SUPPORTED, and DXVK carries on without sharing.
 * SPDX-License-Identifier: LGPL-2.1-or-later
 */
#include "gdi.h"

#define KMT(name) GDI LONG name(const void *args) { (void)args; return (LONG)0xC00000BB; /* STATUS_NOT_SUPPORTED */ }

KMT(D3DKMTCloseAdapter)
KMT(D3DKMTCreateDCFromMemory)
KMT(D3DKMTCreateDevice)
KMT(D3DKMTCreateKeyedMutex2)
KMT(D3DKMTDestroyAllocation)
KMT(D3DKMTDestroyDCFromMemory)
KMT(D3DKMTDestroyDevice)
KMT(D3DKMTDestroyKeyedMutex)
KMT(D3DKMTDestroySynchronizationObject)
KMT(D3DKMTEscape)
KMT(D3DKMTOpenAdapterFromLuid)
KMT(D3DKMTOpenAdapterFromGdiDisplayName)
KMT(D3DKMTOpenKeyedMutex)
KMT(D3DKMTOpenResource2)
KMT(D3DKMTOpenResourceFromNtHandle)
KMT(D3DKMTOpenSyncObjectFromNtHandle)
KMT(D3DKMTOpenSynchronizationObject)
KMT(D3DKMTQueryResourceInfo)
KMT(D3DKMTQueryResourceInfoFromNtHandle)
KMT(D3DKMTShareObjects)
