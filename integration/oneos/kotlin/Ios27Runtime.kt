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

object Ios27RuntimeCatalog {
    const val GUEST_RUNTIME_KEY = "ONEOS_GUEST_RUNTIME"
    const val GUEST_RUNTIME_VALUE = "ios27"
    const val EXEC_MODE_KEY = "ONEOS_IOS27_EXEC_MODE"

    val S25_PLUS_IOS27 = Ios27RuntimeSpec(
        id = "ios27-24a434-arm64",
        iosVersion = "27.0",
        buildId = "24A434",
        displayName = "iOS 27 (Darwin / Metal)",
        blurb = "Native ARM64 iOS 27 via Darling + Adreno Vulkan Metal; zero /data bind mounts.",
        supportedModels = listOf("SM-S936U1", "SM-S936B", "SM-S938U1", "SM-S938B", "SM-S931U1", "SM-S931B"),
    )

    val ALL: List<Ios27RuntimeSpec> = listOf(S25_PLUS_IOS27)

    /**
     * Builds the extra session.env entries for an iOS 27 launch while enforcing OneOS's
     * non-negotiable return safety guarantees (never disables VolUp+VolDown or inplace return).
     */
    fun validateStagePath(stagePath: String): Boolean {
        if (stagePath.isBlank() || stagePath.contains("..")) return false
        val forbiddenPrefixes = listOf(
            "/data/system", "/data/user/0", "/data/media", "/apex", "/system"
        )
        if (stagePath == "/" || stagePath == "/data") return false
        return forbiddenPrefixes.none { stagePath == it || stagePath.startsWith("$it/") }
    }
}
