#include "Game/TagStore.h"

#include "HAL/FileManager.h"
#include "Misc/ConfigCacheIni.h"
#include "Misc/FileHelper.h"
#include "Misc/Paths.h"

namespace
{
	struct FSection { FString Name; TArray<TPair<FString, FString>> Keys; };
	struct FStore
	{
		TArray<FSection> Sections; // (in the file's order: the file reads as it was written)
		bool bLoaded = false;

		FSection* Find(const TCHAR* Name, bool bAdd)
		{
			for (FSection& S : Sections) if (S.Name == Name) return &S;
			if (!bAdd) return nullptr;
			FSection& S = Sections.AddDefaulted_GetRef();
			S.Name = Name;
			return &S;
		}
	};
	FStore GStore;

	FString StorePath()
	{
		// beside GameUserSettings.ini (Saved/Config/WindowsEditor in the editor, Saved/Config/Windows packaged). (Not from
		// GGameUserSettingsIni: in this engine that is the config branch's name, "GameUserSettings", not a path - the first
		// try wrote TAG.ini into the engine's Binaries folder.)
		static const FString P = FPaths::ConvertRelativePathToFull(
			FPaths::GetPath(FConfigCacheIni::GetDestIniFilename(TEXT("GameUserSettings"), nullptr, *FPaths::GeneratedConfigDir())) / TEXT("TAG.ini"));
		return P;
	}

	void Parse(const FString& Text)
	{
		TArray<FString> Lines;
		Text.ParseIntoArrayLines(Lines, false);
		FSection* Cur = nullptr;
		for (const FString& L : Lines)
		{
			if (L.IsEmpty() || L[0] == TCHAR(';')) continue;
			if (L[0] == TCHAR('[') && L.EndsWith(TEXT("]")))
			{
				Cur = GStore.Find(*L.Mid(1, L.Len() - 2), true);
				continue;
			}
			int32 Eq = INDEX_NONE;
			if (!Cur || !L.FindChar(TCHAR('='), Eq)) continue;
			Cur->Keys.Emplace(L.Left(Eq), L.Mid(Eq + 1));
		}
	}

	void Write()
	{
		FString Text = TEXT("; TAG Gridiron's own saved settings (Game/TagStore.h) - not GameUserSettings.ini, which the engine wipes on a version change\r\n");
		for (const FSection& S : GStore.Sections)
		{
			if (S.Keys.IsEmpty()) continue;
			Text += FString::Printf(TEXT("\r\n[%s]\r\n"), *S.Name);
			for (const TPair<FString, FString>& K : S.Keys) Text += FString::Printf(TEXT("%s=%s\r\n"), *K.Key, *K.Value);
		}
		IFileManager::Get().MakeDirectory(*FPaths::GetPath(StorePath()), true);
		if (!FFileHelper::SaveStringToFile(Text, *StorePath(), FFileHelper::EEncodingOptions::ForceUTF8WithoutBOM))
			UE_LOG(LogTemp, Warning, TEXT("TAG store: could not write %s"), *StorePath());
	}

	/** The file, the first time anything asks: read it, or make it from GameUserSettings.ini's [TAG.*] sections. */
	void Load()
	{
		if (GStore.bLoaded) return;
		GStore.bLoaded = true;
		FString Text;
		if (FFileHelper::LoadFileToString(Text, *StorePath()))
		{
			Parse(Text);
			return;
		}
		// first run with the store: what GameUserSettings.ini kept moves over (GameUserSettings.ini itself is left alone)
		int32 NSec = 0, NKeys = 0;
		if (GConfig)
		{
			TArray<FString> Names;
			GConfig->GetSectionNames(GGameUserSettingsIni, Names);
			for (const FString& N : Names)
			{
				if (!N.StartsWith(TEXT("TAG."))) continue;
				TArray<FString> Lines;
				if (!GConfig->GetSection(*N, Lines, GGameUserSettingsIni) || Lines.IsEmpty()) continue;
				FSection* S = GStore.Find(*N, true);
				for (const FString& L : Lines)
				{
					int32 Eq = INDEX_NONE;
					if (!L.FindChar(TCHAR('='), Eq)) continue;
					S->Keys.Emplace(L.Left(Eq), L.Mid(Eq + 1));
					++NKeys;
				}
				++NSec;
			}
		}
		Write();
		UE_LOG(LogTemp, Display, TEXT("TAG store: %s made, %d [TAG.*] sections (%d keys) moved over from GameUserSettings.ini"), *StorePath(), NSec, NKeys);
	}
}

bool TagStore::GetString(const TCHAR* Section, const TCHAR* Key, FString& Out)
{
	Load();
	if (const FSection* S = GStore.Find(Section, false))
		for (const TPair<FString, FString>& K : S->Keys)
			if (K.Key == Key) { Out = K.Value; return true; }
	return false;
}

bool TagStore::GetInt(const TCHAR* Section, const TCHAR* Key, int32& Out)
{
	FString V;
	if (!GetString(Section, Key, V) || V.IsEmpty()) return false;
	Out = FCString::Atoi(*V);
	return true;
}

bool TagStore::GetFloat(const TCHAR* Section, const TCHAR* Key, float& Out)
{
	FString V;
	if (!GetString(Section, Key, V) || V.IsEmpty()) return false;
	Out = FCString::Atof(*V);
	return true;
}

bool TagStore::GetBool(const TCHAR* Section, const TCHAR* Key, bool& Out)
{
	FString V;
	if (!GetString(Section, Key, V) || V.IsEmpty()) return false;
	Out = FCString::ToBool(*V);
	return true;
}

void TagStore::SetString(const TCHAR* Section, const TCHAR* Key, const FString& Value)
{
	Load();
	FSection* S = GStore.Find(Section, true);
	for (TPair<FString, FString>& K : S->Keys)
		if (K.Key == Key) { K.Value = Value; return; }
	S->Keys.Emplace(Key, Value);
}

void TagStore::SetInt(const TCHAR* Section, const TCHAR* Key, int32 Value) { SetString(Section, Key, FString::FromInt(Value)); }
void TagStore::SetFloat(const TCHAR* Section, const TCHAR* Key, float Value) { SetString(Section, Key, FString::SanitizeFloat(Value)); }
void TagStore::SetBool(const TCHAR* Section, const TCHAR* Key, bool Value) { SetString(Section, Key, Value ? TEXT("True") : TEXT("False")); }

void TagStore::RemoveKey(const TCHAR* Section, const TCHAR* Key)
{
	Load();
	if (FSection* S = GStore.Find(Section, false)) S->Keys.RemoveAll([Key](const TPair<FString, FString>& K) { return K.Key == Key; });
}

void TagStore::EmptySection(const TCHAR* Section)
{
	Load();
	if (FSection* S = GStore.Find(Section, false)) S->Keys.Reset();
}

void TagStore::Flush()
{
	Load();
	Write();
}

FString TagStore::Path() { return StorePath(); }
