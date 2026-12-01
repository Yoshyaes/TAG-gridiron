// Everything the game keeps between runs - the settings and volumes, captions, the controls' remaps, the created players,
// cuts and depth charts, the ability edits, the feel switches, the booth's recently-used lines - in one file of its own:
// Saved/Config/<platform>/TAG.ini, every section [TAG.*], read and written only here.
//
// Not GameUserSettings.ini: UGameUserSettings::ValidateSettings deletes that whole file's contents at startup whenever its
// [/Script/Engine.GameUserSettings] Version is missing or old (a hand-made file, a fresh install, an engine upgrade), and
// every [TAG.*] section kept there went with it. This file the engine neither validates nor rewrites: it is parsed and
// written here, as plain "[Section]" / "Key=Value" lines (a value is the rest of its line, '=' and all).
//
// The first run without the file copies every [TAG.*] section GameUserSettings.ini still holds into it (and logs it);
// from then on GameUserSettings.ini is not read for them, and is left as it is.
#pragma once

#include "CoreMinimal.h"

namespace TagStore
{
	bool GetString(const TCHAR* Section, const TCHAR* Key, FString& Out);
	bool GetInt(const TCHAR* Section, const TCHAR* Key, int32& Out);
	bool GetFloat(const TCHAR* Section, const TCHAR* Key, float& Out);
	bool GetBool(const TCHAR* Section, const TCHAR* Key, bool& Out);
	void SetString(const TCHAR* Section, const TCHAR* Key, const FString& Value);
	void SetInt(const TCHAR* Section, const TCHAR* Key, int32 Value);
	void SetFloat(const TCHAR* Section, const TCHAR* Key, float Value);
	void SetBool(const TCHAR* Section, const TCHAR* Key, bool Value);
	void RemoveKey(const TCHAR* Section, const TCHAR* Key);
	void EmptySection(const TCHAR* Section);
	/** Written to disk now (every setter leaves it to the caller's Flush, as GConfig did). */
	void Flush();
	/** The file (for logs and tools). */
	FString Path();
}
