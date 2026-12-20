package com.fahadali.oneos.core.model

/**
 * Standalone iOS 27 (Darwin / Darling + Adreno Vulkan Metal) guest runtime descriptor
 * for OneOS. Lives in its own file so active upstream OneOS commits rarely collide.
 */
enum class Ios27ExecMode(val envValue: String) {
    /** Full OneOS container takeover (rooted Samsung Galaxy; 100% CPU/RAM, zero /data binds). */
    ONEOS_CONTAINER("oneos-container"),
    /** Safe non-root Android userspace preview (org.ios27.host; cannot brick the phone). */
    ANDROID_USERSPACE("android-userspace"),
}

data class Ios27RuntimeSpec(
    val id: String,
    val iosVersion: String,
    val buildId: String,
    val displayName: String,
    val blurb: String,
    val supportedModels: List<String>,
    val minBatteryPercent: Int = 30,
    val maxBatteryTempC: Double = 46.0,
    val defaultFps: Int = 60,
    val headlessFps: Int = 30,
)

data class Ios27PreflightInput(
    val stagePath: String,
    val execMode: Ios27ExecMode,
    val batteryPercent: Int,
    val batteryTempC: Double,
    val returnKeysEnabled: Boolean = true,
    val returnMode: String = "inplace",
    val returnMaxSeconds: Int = 600,
    val hasForbiddenTunnelKeys: Boolean = false,
)

data class Ios27PreflightResult(
    val ok: Boolean,
    val blockers: List<String>,
)

object Ios27RuntimeCatalog {
    const val GUEST_RUNTIME_KEY = "ONEOS_GUEST_RUNTIME"
    const val GUEST_RUNTIME_VALUE = "ios27"
    const val EXEC_MODE_KEY = "ONEOS_IOS27_EXEC_MODE"
    const val DEFAULT_ONEOS_STAGE = "/data/local/tmp/oneos/ios27"
    const val SAFE_USERSPACE_STAGE = "/data/user/0/org.ios27.host/files/oneos-ios27-stage"

    val S25_PLUS_IOS27 = Ios27RuntimeSpec(
        id = "ios27-24a434-arm64",
        iosVersion = "27.0",
        buildId = "24A434",
        displayName = "iOS 27 (Darwin / Metal)",
        blurb = "Native ARM64 iOS 27 via Darling + Adreno Vulkan Metal + NEON HWC display; zero /data bind mounts.",
        supportedModels = listOf("SM-S936U1", "SM-S936B", "SM-S938U1", "SM-S938B", "SM-S931U1", "SM-S931B"),
    )

    val ALL: List<Ios27RuntimeSpec> = listOf(S25_PLUS_IOS27)

    /**
     * Enforces hard host-data isolation: iOS 27 never mounts over One UI user/system/apex trees.
     */
    fun validateStagePath(stagePath: String): Boolean {
        if (stagePath.isBlank() || stagePath.contains("..") || !stagePath.startsWith("/")) return false
        val forbiddenExact = setOf("/", "/data", "/data/system", "/data/user", "/data/user/0", "/data/media", "/apex", "/system")
        if (stagePath in forbiddenExact) return false
        val forbiddenPrefixes = listOf("/data/system/", "/data/media/", "/apex/", "/system/")
        return forbiddenPrefixes.none { stagePath.startsWith(it) }
    }

    /**
     * Evaluates OneOS + iOS 27 non-brick preflight invariants before any launch attempt.
     */
    fun evaluatePreflight(
        input: Ios27PreflightInput,
        spec: Ios27RuntimeSpec = S25_PLUS_IOS27,
    ): Ios27PreflightResult {
        val blockers = mutableListOf<String>()
        if (!validateStagePath(input.stagePath)) {
            blockers += "Unsafe stage path '${input.stagePath}' (must stay inside isolated stage)"
        }
        if (!input.returnKeysEnabled) {
            blockers += "ONEOS_RETURN_KEYS must stay 1 (VolUp+VolDown 3s escape chord cannot be disabled)"
        }
        if (input.returnMode != "inplace" && input.returnMode != "reboot") {
            blockers += "Invalid ONEOS_RETURN_MODE='${input.returnMode}'"
        }
        if (input.returnMaxSeconds !in 300..900) {
            blockers += "ONEOS_RETURN_MAX=${input.returnMaxSeconds} must be within 300..900 seconds"
        }
        if (input.hasForbiddenTunnelKeys) {
            blockers += "ONEOS_TUNNEL_* keys are forbidden"
        }
        if (input.batteryPercent < spec.minBatteryPercent) {
            blockers += "Battery ${input.batteryPercent}% is below safety floor ${spec.minBatteryPercent}%"
        }
        if (input.batteryTempC > spec.maxBatteryTempC) {
            blockers += "Battery temp ${input.batteryTempC}C exceeds safety ceiling ${spec.maxBatteryTempC}C"
        }
        return Ios27PreflightResult(ok = blockers.isEmpty(), blockers = blockers)
    }

    /**
     * Builds validated environment overrides for oneos_ios27_switch.sh, preserving every safety lock.
     */
    fun buildSwitchEnv(
        input: Ios27PreflightInput,
        fps: Int = S25_PLUS_IOS27.defaultFps,
        prepareOnly: Boolean = false,
    ): Map<String, String> {
        val check = evaluatePreflight(input)
        require(check.ok) { "iOS 27 preflight refused: ${check.blockers.joinToString("; ")}" }
        val clampedFps = fps.coerceIn(15, 120)
        val env = linkedMapOf(
            GUEST_RUNTIME_KEY to GUEST_RUNTIME_VALUE,
            EXEC_MODE_KEY to input.execMode.envValue,
            "ONEOS_IOS27_ROOT" to input.stagePath,
            "ONEOS_IOS27_FPS" to clampedFps.toString(),
            "ONEOS_RETURN_KEYS" to "1",
            "ONEOS_RETURN_MODE" to input.returnMode,
            "ONEOS_RETURN_MAX" to input.returnMaxSeconds.toString(),
        )
        if (prepareOnly) {
            env["ONEOS_PREPARE_ONLY"] = "1"
        }
        return env
    }
}
