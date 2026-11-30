#!/usr/bin/env python3
"""vk_spec.py - the Khronos vk.xml -> spec/vk.spec, the commands and
extensions vulkan-1.dll knows (phase 8a).

    vk_spec.py third_party/dxvk/include/vulkan/registry/vk.xml > spec/vk.spec

Lines:
  x NAME i|d ok|hide [why]      an extension (instance/device); hidden ones are
                                filtered out of what the program sees
  c NAME RET KINDS PROVIDER FLAGS
                                a command: RET and KINDS (comma separated, '-'
                                for none) are argument kinds as in
                                tools/gen_gl.py, plus 'alloc'
                                (VkAllocationCallbacks *: never reaches the
                                host). FLAGS: e exported by vulkan-1.dll,
                                i instance level (else device level), g global
                                (no instance), p handled in the PE,
                                w window system (the host, win_vk.c), m done by
                                hand in the driver (src/gui/vulkan.c), '-' none.

What is kept: core Vulkan 1.0-1.3 and the extensions a Windows driver could
show. Hidden: other platforms' extensions, provisional ones, Win32 handle
sharing, KHR_display & co, fd-based external objects, and every extension
whose structures carry function pointers (debug_report, debug_utils...): the
host would call Windows-ABI code.

SPDX-License-Identifier: LGPL-2.1-or-later
"""
import re
import sys
import xml.etree.ElementTree as ET

MAX_VERSION = (1, 3)
EXPORT_EXTS = {'VK_KHR_surface', 'VK_KHR_swapchain', 'VK_KHR_win32_surface'}
HIDE = {
    'VK_EXT_headless_surface': 'surface type a Windows driver does not have',
    'VK_KHR_display': 'no direct display', 'VK_KHR_display_swapchain': 'no direct display',
    'VK_KHR_get_display_properties2': 'no direct display', 'VK_EXT_direct_mode_display': 'no direct display',
    'VK_EXT_acquire_drm_display': 'no direct display', 'VK_EXT_display_surface_counter': 'no direct display',
    'VK_EXT_display_control': 'no direct display',
    'VK_KHR_external_memory_fd': 'fd handles', 'VK_KHR_external_semaphore_fd': 'fd handles',
    'VK_KHR_external_fence_fd': 'fd handles', 'VK_EXT_external_memory_dma_buf': 'fd handles',
    'VK_EXT_queue_family_foreign': 'fd handles', 'VK_EXT_physical_device_drm': 'Linux device numbers',
    'VK_EXT_image_drm_format_modifier': 'Linux buffer sharing',
}
GLOBAL = {'vkCreateInstance', 'vkEnumerateInstanceVersion', 'vkEnumerateInstanceExtensionProperties',
          'vkEnumerateInstanceLayerProperties', 'vkGetInstanceProcAddr'}
PE = {'vkGetInstanceProcAddr', 'vkGetDeviceProcAddr'}
WSI = {'vkCreateWin32SurfaceKHR', 'vkGetPhysicalDeviceWin32PresentationSupportKHR', 'vkDestroySurfaceKHR',
       'vkGetPhysicalDeviceSurfaceCapabilitiesKHR', 'vkGetPhysicalDeviceSurfaceCapabilities2KHR',
       'vkCreateSwapchainKHR', 'vkDestroySwapchainKHR', 'vkQueuePresentKHR'}
MANUAL = {'vkCreateInstance', 'vkEnumerateInstanceVersion', 'vkEnumerateInstanceExtensionProperties',
          'vkEnumerateInstanceLayerProperties', 'vkEnumerateDeviceExtensionProperties',
          'vkEnumerateDeviceLayerProperties', 'vkGetPhysicalDeviceProperties', 'vkGetPhysicalDeviceProperties2',
          'vkCreateDevice', 'vkCreateSwapchainKHR', 'vkDestroyInstance', 'vkDestroyDevice'}
BASE = {
    'uint8_t': 'u8', 'int8_t': 'i8', 'uint16_t': 'u16', 'int16_t': 'i16', 'uint32_t': 'u32', 'int32_t': 'i32',
    'int': 'i32', 'uint64_t': 'u64', 'int64_t': 'i64', 'size_t': 'u64', 'float': 'f32', 'double': 'f64',
    'void': 'void', 'VkBool32': 'u32', 'VkFlags': 'u32', 'VkFlags64': 'u64', 'VkSampleMask': 'u32',
    'VkDeviceSize': 'u64', 'VkDeviceAddress': 'u64',
}


def api_ok(e):
    a = e.get('api')
    return a is None or 'vulkan' in a.split(',')


def main():
    root = ET.parse(sys.argv[1]).getroot()
    types = {}
    for t in root.iter('type'):
        n = t.get('name') or (t.find('name').text if t.find('name') is not None else None)
        if n and api_ok(t):
            types.setdefault(n, t)

    def resolve(n):
        seen = 0
        while n in types and types[n].get('alias') and seen < 8:
            n = types[n].get('alias')
            seen += 1
        return n

    def has_callback(n, depth=0):
        """a struct with a function pointer member (not VkAllocationCallbacks)"""
        n = resolve(n)
        t = types.get(n)
        if t is None or t.get('category') not in ('struct', 'union') or n == 'VkAllocationCallbacks' or depth > 4:
            return False
        for m in t.findall('member'):
            mt = m.find('type').text
            if types.get(resolve(mt)) is not None and types[resolve(mt)].get('category') == 'funcpointer':
                return True
        return False

    def kind(param):
        tname = param.find('type').text
        text = ''.join(param.itertext())
        if '*' in text or '[' in text:
            return 'alloc' if tname == 'VkAllocationCallbacks' else 'ptr'
        n = resolve(tname)
        if n in BASE:
            return BASE[n]
        t = types.get(n)
        cat = t.get('category') if t is not None else None
        if cat == 'handle':
            return 'ptr' if 'VK_DEFINE_HANDLE' in ''.join(t.itertext()) else 'u64'
        if cat == 'enum':
            return 'i32'
        if cat == 'bitmask':
            return 'u64' if 'VkFlags64' in ''.join(t.itertext()) else 'u32'
        if cat == 'funcpointer':
            return 'cb'
        if cat == 'basetype':
            body = ''.join(t.itertext())
            m = re.search(r'typedef\s+(\w+)', body)
            if m and m.group(1) in BASE:
                return BASE[m.group(1)]
            return 'ptr'
        return 'struct:' + n

    commands, alias_of = {}, {}
    for c in root.find('commands').findall('command'):
        if not api_ok(c):
            continue
        if c.get('alias'):
            alias_of[c.get('name')] = c.get('alias')
            continue
        proto = c.find('proto')
        name = proto.find('name').text
        ret = proto.find('type').text
        params = [p for p in c.findall('param') if api_ok(p)]
        commands[name] = {
            'ret': 'void' if ret == 'void' else ('cb' if ret.startswith('PFN_') else BASE.get(ret, 'i32' if ret == 'VkResult' else None)),
            'kinds': [kind(p) for p in params],
            'first': params[0].find('type').text if params else None,
        }
        if commands[name]['ret'] is None:
            commands[name]['ret'] = kind(proto)

    providers = {}           # command -> first allowed provider

    def note(cmd, prov):
        providers.setdefault(cmd, prov)

    for f in root.findall('feature'):
        if 'vulkan' not in f.get('api', 'vulkan').split(','):
            continue
        num = tuple(int(x) for x in f.get('number').split('.'))
        if num > MAX_VERSION:
            continue
        for r in f.findall('require'):
            for c in r.findall('command'):
                # 1.4.3xx splits each version into internal base/compute/graphics parts
                note(c.get('name'), re.sub(r'^VK_(BASE|COMPUTE|GRAPHICS)_VERSION', 'VK_VERSION', f.get('name')))

    exts = []
    hidden = {}
    for e in root.find('extensions').findall('extension'):
        if 'vulkan' not in (e.get('supported') or '').split(','):
            continue
        name = e.get('name')
        why = None
        if e.get('provisional') == 'true':
            why = 'provisional'
        elif e.get('platform') and name != 'VK_KHR_win32_surface':
            if e.get('platform') != 'win32':
                continue                     # another platform: never listed
            why = 'Win32 handles'
        elif name in HIDE:
            why = HIDE[name]
        reqcmds = []
        for r in e.findall('require'):
            if not api_ok(r):
                continue
            for t in r.findall('type'):
                if not why and has_callback(t.get('name')):
                    why = 'function pointers in its structures'
            reqcmds += [c.get('name') for c in r.findall('command')]
        dep = e.get('depends') or e.get('requires') or ''
        if not why and any(d in hidden for d in re.findall(r'VK_\w+', dep)):
            why = 'depends on a hidden extension'
        for cmd in reqcmds:
            base = alias_of.get(cmd, cmd)
            if base in commands and any(k.startswith('struct:') for k in commands[base]['kinds']):
                why = why or 'a structure passed by value'
        if why:
            hidden[name] = why
        exts.append((name, 'i' if e.get('type') == 'instance' else 'd', why))
        if not why:
            for cmd in reqcmds:
                note(cmd, name)

    out = ['# spec/vk.spec - generated by tools/vk_spec.py from the Khronos vk.xml; do not edit.',
           '# x NAME instance|device ok|hide [why]',
           '# c NAME RET KINDS PROVIDER FLAGS (e export, i instance level, g global, p PE, w host WSI, m driver by hand)']
    for name, typ, why in exts:
        out.append('x %s %s %s' % (name, typ, 'hide ' + why if why else 'ok'))
    for cmd in sorted(providers, key=lambda n: (providers[n].startswith('VK_VERSION') is False, n)):
        base = alias_of.get(cmd, cmd)
        info = commands.get(base)
        if info is None:
            continue
        kinds = info['kinds']
        if any(k.startswith('struct:') for k in kinds):
            sys.exit('vk_spec.py: %s passes a structure by value' % cmd)
        if 'cb' in kinds and cmd not in PE:
            sys.exit('vk_spec.py: %s takes a function pointer' % cmd)
        prov = providers[cmd]
        flags = ''
        if prov.startswith('VK_VERSION') or prov in EXPORT_EXTS:
            flags += 'e'
        if cmd not in GLOBAL and info["first"] in ("VkInstance", "VkPhysicalDevice"):
            flags += "i"
        if cmd in GLOBAL:
            flags += 'g'
        if cmd in PE:
            flags += 'p'
        if cmd in WSI or base in WSI:
            flags += 'w'
        if cmd in MANUAL or base in MANUAL:
            flags += 'm'
        out.append('c %s %s %s %s %s' % (cmd, info['ret'], ','.join(kinds) or '-', prov, flags or '-'))
    print('\n'.join(out))


if __name__ == '__main__':
    main()
