package com.fahadali.oneos.core.model

import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertTrue
import org.junit.Test

class Ios27RuntimeTest {
    @Test
    fun stagePathValidationBlocksHostTreesAndTraversal() {
        assertTrue(Ios27RuntimeCatalog.validateStagePath(Ios27RuntimeCatalog.DEFAULT_ONEOS_STAGE))
        assertTrue(Ios27RuntimeCatalog.validateStagePath(Ios27RuntimeCatalog.SAFE_USERSPACE_STAGE))
        assertFalse(Ios27RuntimeCatalog.validateStagePath(""))
        assertFalse(Ios27RuntimeCatalog.validateStagePath("/"))
        assertFalse(Ios27RuntimeCatalog.validateStagePath("/data"))
        assertFalse(Ios27RuntimeCatalog.validateStagePath("/data/user/0"))
        assertFalse(Ios27RuntimeCatalog.validateStagePath("/data/system/packages.xml"))
        assertFalse(Ios27RuntimeCatalog.validateStagePath("/data/media/0"))
        assertFalse(Ios27RuntimeCatalog.validateStagePath("/apex/com.android.art"))
        assertFalse(Ios27RuntimeCatalog.validateStagePath("/data/local/tmp/oneos/../system"))
    }

    @Test
    fun preflightEnforcesNonBrickSafetyInvariants() {
        val valid = Ios27PreflightInput(
            stagePath = Ios27RuntimeCatalog.DEFAULT_ONEOS_STAGE,
            execMode = Ios27ExecMode.ONEOS_CONTAINER,
            batteryPercent = 85,
            batteryTempC = 36.5,
        )
        assertTrue(Ios27RuntimeCatalog.evaluatePreflight(valid).ok)

        val noReturnKeys = Ios27RuntimeCatalog.evaluatePreflight(valid.copy(returnKeysEnabled = false))
        assertFalse(noReturnKeys.ok)
        assertTrue(noReturnKeys.blockers.any { "ONEOS_RETURN_KEYS" in it })

        val lowBattery = Ios27RuntimeCatalog.evaluatePreflight(valid.copy(batteryPercent = 18))
        assertFalse(lowBattery.ok)
        assertTrue(lowBattery.blockers.any { "Battery" in it })

        val hotPhone = Ios27RuntimeCatalog.evaluatePreflight(valid.copy(batteryTempC = 48.5))
        assertFalse(hotPhone.ok)
        assertTrue(hotPhone.blockers.any { "temp" in it.lowercase() })

        val tunnelBan = Ios27RuntimeCatalog.evaluatePreflight(valid.copy(hasForbiddenTunnelKeys = true))
        assertFalse(tunnelBan.ok)
        assertTrue(tunnelBan.blockers.any { "ONEOS_TUNNEL" in it })
    }

    @Test
    fun buildSwitchEnvAlwaysLocksReturnKeysAndSupportsDryRun() {
        val input = Ios27PreflightInput(
            stagePath = Ios27RuntimeCatalog.SAFE_USERSPACE_STAGE,
            execMode = Ios27ExecMode.ANDROID_USERSPACE,
            batteryPercent = 90,
            batteryTempC = 35.0,
        )
        val env = Ios27RuntimeCatalog.buildSwitchEnv(input, fps = 60, prepareOnly = true)
        assertEquals("ios27", env["ONEOS_GUEST_RUNTIME"])
        assertEquals("android-userspace", env["ONEOS_IOS27_EXEC_MODE"])
        assertEquals("1", env["ONEOS_RETURN_KEYS"])
        assertEquals("inplace", env["ONEOS_RETURN_MODE"])
        assertEquals("1", env["ONEOS_PREPARE_ONLY"])
        assertEquals("60", env["ONEOS_IOS27_FPS"])
    }
}
