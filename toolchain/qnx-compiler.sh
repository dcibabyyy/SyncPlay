# Sourced by the QNX build scripts after loading the target profile.
configure_qnx_compiler() {
    local compiler=${SYNCPLAY_QNX_CC:-${target}-gcc}
    local machine

    if [[ -z ${SYNCPLAY_QNX_CC:-} ]] && ! command -v "$compiler" >/dev/null; then
        compiler=${SYNCPLAY_QNX_QCC:-qcc}
        if ! command -v "$compiler" >/dev/null || [[ ! -d ${QNX_TARGET:-} || $QNX_TARGET == / ]]; then
            printf 'Missing authorized QNX 6.5 compiler/sysroot. Activate the SDP or set SYNCPLAY_QNX_CC to the matching cross-compiler.\n' >&2
            return 1
        fi
        qnx_compile=("$compiler" -Vgcc_ntoarmv7le -Wc,-std=c99,-Wall,-Wextra,-Werror)
        qnx_sysroot=$QNX_TARGET
        qnx_compiler_target=gcc_ntoarmv7le
        return
    fi

    if ! command -v "$compiler" >/dev/null; then
        printf 'QNX compiler not found: %s\n' "$compiler" >&2
        return 1
    fi
    machine=$("$compiler" -dumpmachine) || return 1
    qnx_sysroot=$("$compiler" -print-sysroot) || return 1
    if [[ $machine != "$target" && $machine != arm-unknown-nto-qnx6.5.0eabi ]]; then
        printf 'Expected a QNX 6.5 ARM EABI compiler. Found %s.\n' "$machine" >&2
        return 1
    fi
    if [[ ! -d $qnx_sysroot || $qnx_sysroot == / ]]; then
        printf 'The compiler must have a dedicated QNX sysroot.\n' >&2
        return 1
    fi
    qnx_compile=("$compiler" "${target_cflags[@]}" -std=c99 -Wall -Wextra -Werror)
    qnx_compiler_target=$machine
}
