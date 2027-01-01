// The automation interfaces of KOMPAS-3D, generated from the type libraries of its SDK.
#pragma once


#include <windows.h>
#include <comdef.h>

#pragma warning(push)
#pragma warning(disable : 4192 4278 4471)
#import "ksConstants.tlb" rename_namespace("ks") exclude("LPDISPATCH")
#import "ksConstants3D.tlb" rename_namespace("ks3d")
#import "kAPI5.tlb" rename_namespace("api5") named_guids rename("min", "min5") rename("max", "max5")
#import "kAPI7.tlb" rename_namespace("api7") named_guids rename("min", "min7") rename("max", "max7")
#pragma warning(pop)
