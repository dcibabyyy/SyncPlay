# Ford Bezel Diagnostics identifies the intended APIM. The ABI is provisional.
readonly apim_assembly=GB5T-14G371-CFC
readonly apim_hardware=GB5T-14G380-BC
readonly apim_sync_build=3.4.23188
readonly target=arm-fmods-nto-qnx6.5.0eabi
readonly arm_arch=armv7-a
readonly arm_float_abi=softfp
readonly -a target_cflags=("-march=$arm_arch" -mfpu=vfpv3-d16 "-mfloat-abi=$arm_float_abi")
