# @file
# Script to Build UEFI firmware for SM8750 (PakalaPkg)
#
# Copyright (c) Microsoft Corporation.
# SPDX-License-Identifier: BSD-2-Clause-Patent
##
import datetime
import logging
import os
import uuid
from io import StringIO
from pathlib import Path

SiliconName = "Sm8750"
PlatformName = "Pakala"
PackageName = PlatformName + "Pkg"

from edk2toolext.environment import shell_environment
from edk2toolext.environment.uefi_build import UefiBuilder
from edk2toolext.invocables.edk2_platform_build import BuildSettingsManager
from edk2toolext.invocables.edk2_pr_eval import PrEvalSettingsManager
from edk2toolext.invocables.edk2_setup import (RequiredSubmodule,
                                               SetupSettingsManager)
from edk2toolext.invocables.edk2_update import UpdateSettingsManager
from edk2toolext.invocables.edk2_parse import ParseSettingsManager
from edk2toollib.utility_functions import RunCmd


class CommonPlatform():
    PackagesSupported = (PackageName,)
    ArchSupported = ("AARCH64",)
    TargetsSupported = ("DEBUG", "RELEASE", "NOOPT")
    Scopes = (PlatformName, 'gcc_aarch64_linux', 'edk2-build', 'cibuild', 'configdata')
    WorkspaceRoot = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
    PackagesPath = (
        "Platforms",
        "MU_BASECORE",
        "Common/MU",
        "Common/MU_OEM_SAMPLE",
        "Features/DFCI",
        "Features/CONFIG",
        "Binaries",
        "Silicon/QC/" + SiliconName
    )


class SettingsManager(UpdateSettingsManager, SetupSettingsManager, PrEvalSettingsManager, ParseSettingsManager):

    def GetPackagesSupported(self):
        return CommonPlatform.PackagesSupported

    def GetArchitecturesSupported(self):
        return CommonPlatform.ArchSupported

    def GetTargetsSupported(self):
        return CommonPlatform.TargetsSupported

    def GetRequiredSubmodules(self):
        return [
            RequiredSubmodule("Binaries", True),
            RequiredSubmodule("Common/MU_OEM_SAMPLE", True),
            RequiredSubmodule("Common/MU", True),
            RequiredSubmodule("Features/CONFIG", True),
            RequiredSubmodule("Features/DFCI", True),
            RequiredSubmodule("MU_BASECORE", True),
            RequiredSubmodule("Platforms/OpensslPkg/Library/OpensslLib/openssl", True),
            RequiredSubmodule("Platforms/MbedTlsPkg/Library/MbedTlsLib/mbedtls", True),
            RequiredSubmodule("Platforms/CranePkg", True),
        ]

    def SetArchitectures(self, list_of_requested_architectures):
        unsupported = set(list_of_requested_architectures) - set(self.GetArchitecturesSupported())
        if len(unsupported) > 0:
            errorString = "Unsupported Architecture Requested: " + " ".join(unsupported)
            logging.critical(errorString)
            raise Exception(errorString)
        self.ActualArchitectures = list_of_requested_architectures

    def GetWorkspaceRoot(self):
        return CommonPlatform.WorkspaceRoot

    def GetActiveScopes(self):
        return CommonPlatform.Scopes

    def FilterPackagesToTest(self, changedFilesList: list, potentialPackagesList: list) -> list:
        build_these_packages = []
        possible_packages = potentialPackagesList.copy()
        for f in changedFilesList:
            if "BaseTools" in f:
                if os.path.splitext(f) not in [".txt", ".md"]:
                    build_these_packages = possible_packages
                    break
            if "platform-build-run-steps.yml" in f:
                build_these_packages = possible_packages
                break
        return build_these_packages

    def GetPlatformDscAndConfig(self) -> tuple:
        return (PackageName + "/" + PlatformName + "NoSb.dsc", {})

    def GetName(self):
        return PackageName

    def GetPackagesPath(self):
        return CommonPlatform.PackagesPath


class PlatformBuilder(UefiBuilder, BuildSettingsManager):

    def __init__(self):
        UefiBuilder.__init__(self)

    def AddCommandLineOptions(self, parserObj):
        parserObj.add_argument('-a', "--arch", dest="build_arch", type=str, default="AARCH64",
            help="Optional - CSV of architecture to build.  AARCH64 is used for PEI and DXE.")

    def RetrieveCommandLineOptions(self, args):
        if args.build_arch.upper() != "AARCH64":
            raise Exception("Invalid Arch Specified.")

    def GetWorkspaceRoot(self):
        return CommonPlatform.WorkspaceRoot

    def GetPackagesPath(self):
        result = [
            shell_environment.GetBuildVars().GetValue("FEATURE_CONFIG_PATH", "")
        ]
        for a in CommonPlatform.PackagesPath:
            result.append(a)
        return result

    def GetActiveScopes(self):
        return CommonPlatform.Scopes

    def GetOutputDirectory(self):
        return self.env.GetValue("OUTPUT_DIRECTORY")

    def GetOutputBinDirectory(self):
        toolchain_tag = self.env.GetValue("TOOL_CHAIN_TAG")
        target = self.env.GetValue("TARGET")
        out_dir = self.env.GetValue("OUTPUT_DIRECTORY")
        return os.path.join(out_dir, f"{target}_{toolchain_tag}")

    def GetDTBName(self):
        target_device = self.env.GetValue("TARGET_DEVICE")
        linenum = target_device.find('-') + 1
        dtbname = target_device[linenum:] + '.dtb'
        return dtbname

    def GetName(self):
        return PackageName

    def GetLoggingLevel(self, loggerType):
        return logging.INFO

    def SetPlatformEnv(self):
        logging.debug("PlatformBuilder SetPlatformEnv")
        self.env.SetValue("PRODUCT_NAME", PlatformName, "Platform Hardcoded")
        self.env.SetValue("ACTIVE_PLATFORM", PackageName + "/" + PlatformName + "NoSb.dsc", "Platform Hardcoded")
        self.env.SetValue("TARGET_ARCH", "AARCH64", "Platform Hardcoded")
        self.env.SetValue("TOOL_CHAIN_TAG", "CLANGPDB", "set default to clangpdb")
        self.env.SetValue("EMPTY_DRIVE", "FALSE", "Default to false")
        self.env.SetValue("RUN_TESTS", "FALSE", "Default to false")
        self.env.SetValue("SHUTDOWN_AFTER_RUN", "FALSE", "Default to false")
        self.env.SetValue("BLD_*_BUILDID_STRING", "Unknown", "Default")
        self.env.SetValue("BUILDREPORTING", "TRUE", "Enabling build report")
        self.env.SetValue("BUILDREPORT_TYPES", "PCD DEPEX FLASH BUILD_FLAGS LIBRARY FIXED_ADDRESS HASH", "Setting build report types")
        self.env.SetValue("BLD_*_MEMORY_PROTECTION", "TRUE", "Default")
        self.env.SetValue("BLD_*_SHIP_MODE", "FALSE", "Default")
        self.env.SetValue("CONF_AUTOGEN_INCLUDE_PATH", self.edk2path.GetAbsolutePathOnThisSystemFromEdk2RelativePath("Platforms", "AndromedaPkg", "Include"), "Platform Defined")
        self.env.SetValue("MU_SCHEMA_DIR", self.edk2path.GetAbsolutePathOnThisSystemFromEdk2RelativePath("Platforms", "AndromedaPkg", "CfgData"), "Platform Defined")
        self.env.SetValue("MU_SCHEMA_FILE_NAME", "AndromedaPkgCfgData.xml", "Platform Hardcoded")
        self.env.SetValue("BLD_*_TARGET_DEVICE", self.env.GetValue("TARGET_DEVICE"), "Default")
        self.env.SetValue("BLD_*_FDT", self.GetDTBName(), "Default")
        return 0

    def PlatformPreBuild(self):
        return 0

    def PlatformPostBuild(self):
        import sys
        import importlib
        logging.info("Building Android Boot Image.")
        sys.path.append(os.path.join(self.GetWorkspaceRoot(), 'PythonLibs'))
        BootImage = getattr(importlib.import_module("PostBuild"), "Bootimg")
        bootimg = BootImage(
            self.GetOutputBinDirectory(),
            self.GetOutputDirectory(),
            self.GetWorkspaceRoot(),
            self.env.GetValue("TARGET_DEVICE"),
            self.GetDTBName(),
            self.GetName(),
            SiliconName
        )
        bootimg.makeAndroidImage()
        return 0

    def FlashRomImage(self):
        return 0


if __name__ == "__main__":
    import argparse
    import sys

    from edk2toolext.invocables.edk2_platform_build import Edk2PlatformBuild
    from edk2toolext.invocables.edk2_setup import Edk2PlatformSetup
    from edk2toolext.invocables.edk2_update import Edk2Update
    SCRIPT_PATH = os.path.relpath(__file__)
    parser = argparse.ArgumentParser(add_help=False)
    parse_group = parser.add_mutually_exclusive_group()
    parse_group.add_argument("--update", "--UPDATE", action='store_true', help="Invokes stuart_update")
    parse_group.add_argument("--setup", "--SETUP", action='store_true', help="Invokes stuart_setup")
    args, remaining = parser.parse_known_args()
    new_args = ["stuart", "-c", SCRIPT_PATH] + remaining
    sys.argv = new_args
    if args.setup:
        Edk2PlatformSetup().Invoke()
    elif args.update:
        Edk2Update().Invoke()
    else:
        Edk2PlatformBuild().Invoke()
