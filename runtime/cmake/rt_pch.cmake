# rt_target_pch(<target> [extra headers...]) attaches a PRIVATE precompiled
# header: a common base plus per-module extras.

function(rt_target_pch target)
    target_precompile_headers(${target} PRIVATE
        <algorithm>
        <array>
        <cstddef>
        <cstdint>
        <cstring>
        <functional>
        <memory>
        <optional>
        <string>
        <string_view>
        <utility>
        <vector>

        <runtime/platform.h>
        <runtime/types.h>
        <runtime/assert.h>
        <runtime/cvar.h>
        <runtime/logging.h>

        ${ARGN}
    )
endfunction()
