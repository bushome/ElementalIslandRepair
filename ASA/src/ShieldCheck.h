#pragma once

// General.FastShieldCheck: does the island's once-a-second shield check in place of the game.
//
// The game's version (EI_ApplySphere on the map's day cycle manager, started as a one-second timer by
// EI_Init) gathers every character inside the sphere, 2.8 km by default, and loops over them in
// Blueprint. Wild creatures are always immune, so almost all of that work is thrown away.
//
// This stops that one timer and does the same steps once a second, asking the server for players and
// tamed creatures only (a group the server keeps for itself, updated when a creature is tamed):
//   1. EI_SyncSphereActor, the game's own function, refreshes the sphere's centre and radius
//   2. nothing more unless bElementalShutdownEnabled and EI_SphereEnabled are both true
//   3. everyone inside who isn't tagged ElementalImmune, wild or dead, and doesn't have the charge
//      buff yet, gets it
// The buff itself does the rest (damage, no fast travel) and is not touched.
//
// The game's timer is started again when the setting is turned off, when the plugin unloads, and if
// anything here fails. Everything runs on the game thread.

#include "API/ARK/Ark.h"

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace ElementalIslandRepair
{
	class ShieldCheck
	{
	public:
		ShieldCheck() = default;
		~ShieldCheck() { Release(); }
		ShieldCheck(const ShieldCheck&) = delete;
		ShieldCheck& operator=(const ShieldCheck&) = delete;

		// Call while the plugin loads: a missing name then stops the load instead of the server.
		void RequireSymbols()
		{
			for (const char* name : {
				"UObject.ProcessEvent(UFunction*,void*)",
				"UClass.GetDefaultObject(bool)",
				"UClass.FindFunctionByName(FName,EIncludeSuperFlag::Type)",
				"UVictoryCore.ServerOctreeOverlapActorsClass(UObject*,UE::Math::TVector<double>,float,EServerOctreeGroup::Type,TSubclassOf<AActor>,bool)",
				"UVictoryCore.StringReferenceToClass(FString&)",
				"APrimalCharacter.HasBuff(TSubclassOf<APrimalBuff>,bool)",
				"APrimalCharacter.IsDeadOrDying()",
				"APrimalDinoCharacter.BPIsTamed()",
				"AActor.ActorHasTag(FName)",
				"APrimalBuff.StaticAddBuff(TSubclassOf<APrimalBuff>,APrimalCharacter*,UPrimalItem*,AActor*,bool)" })
				(void)GetAddress(std::string(name));
			(void)GetAddress(static_cast<const void*>(nullptr), "UFunction.ParmsSize");
			ready_ = true;
		}

		[[nodiscard]] bool Ready() const { return ready_; }
		[[nodiscard]] bool Active() const { return active_; }

		// Once a second. Throws if the game's own check can't be stood in for; call Release() then.
		void Run(ADayCycleManager* clock)
		{
			if (!ready_)
				return;
			const auto start = std::chrono::steady_clock::now();
			const Fields fields = Find(clock);

			// Also catches the game starting its timer again, and a new clock after a map change.
			if (TimerActive(clock))
				ClearTimer(clock);
			clock_ = GetWeakReference(clock);
			active_ = true;

			last_ = Count{};
			clock->ProcessEvent(fields.sync, nullptr);
			if (Value<bool>(clock, fields.shutdown_enabled) && Value<bool>(clock, fields.sphere_enabled))
			{
				const TSubclassOf<APrimalBuff> buff(ChargeBuff());
				for (APrimalCharacter* character : Inside(clock, fields, EServerOctreeGroup::PLAYERS_AND_TAMED_DINOS))
				{
					++last_.found;
					if (!CanBeCharged(character))
						continue;
					++last_.eligible;
					if (character->HasBuff(buff, false))
						continue;
					APrimalBuff::StaticAddBuff(buff, character, nullptr, character, false);
					++last_.charged;
				}
			}
			last_ms_ = Milliseconds(start);
			longest_ms_ = (std::max)(longest_ms_, last_ms_);
			total_ms_ += last_ms_;
			++runs_;
		}

		// Hands the check back to the game. Safe to call at any time on the game thread.
		void Release() noexcept
		{
			if (!std::exchange(active_, false))
				return;
			try
			{
				ADayCycleManager* clock = clock_.Get();
				if (clock != nullptr && !TimerActive(clock))
					StartTimer(clock);
				Log::GetLog()->info("Shield check handed back to the game");
			}
			catch (const std::exception& error)
			{
				Log::GetLog()->error("Shield check could not be handed back, restart the server: {}", error.what());
			}
			catch (...)
			{
				Log::GetLog()->error("Shield check could not be handed back, restart the server");
			}
		}

		[[nodiscard]] std::string Describe() const
		{
			if (!active_)
				return "shield check: the game's own";
			char line[240];
			std::snprintf(line, sizeof line,
				"shield check: this plugin's, %.2f ms last, %.2f ms average, %.2f ms longest; %d players and tames inside, %d can be charged, %d just charged",
				last_ms_, runs_ > 0 ? total_ms_ / static_cast<double>(runs_) : 0.0, longest_ms_, last_.found, last_.eligible, last_.charged);
			return line;
		}

		// Does the game's full search and this plugin's side by side, without charging anyone.
		[[nodiscard]] std::string Compare(ADayCycleManager* clock)
		{
			if (!ready_)
				return "turn General.FastShieldCheck on and reload the plugin itself first";
			const Fields fields = Find(clock);
			clock->ProcessEvent(fields.sync, nullptr);

			auto start = std::chrono::steady_clock::now();
			const std::vector<APrimalCharacter*> few = Inside(clock, fields, EServerOctreeGroup::PLAYERS_AND_TAMED_DINOS);
			const double few_ms = Milliseconds(start);
			start = std::chrono::steady_clock::now();
			const std::vector<APrimalCharacter*> all = Inside(clock, fields, EServerOctreeGroup::PAWNS);
			const double all_ms = Milliseconds(start);

			int eligible = 0;
			int missed = 0;
			std::string first_missed;
			for (APrimalCharacter* character : all)
			{
				if (!CanBeCharged(character))
					continue;
				++eligible;
				if (std::find(few.begin(), few.end(), character) != few.end())
					continue;
				if (missed++ == 0)
					first_missed = AsaApi::IApiUtils::GetClassBlueprint(character->ClassPrivateField()).ToString();
			}
			char line[320];
			std::snprintf(line, sizeof line,
				"radius %.0f; the game's search: %zu characters in %.2f ms, %d can be charged; this plugin's: %zu in %.2f ms, missed %d",
				Value<double>(clock, fields.radius), all.size(), all_ms, eligible, few.size(), few_ms, missed);
			return missed == 0 ? std::string(line) : std::string(line) + " (first: " + first_missed + ")";
		}

	private:
		static constexpr const wchar_t* kTimerFunction = L"EI_ApplySphere";
		static constexpr float kTimerSeconds = 1.0f;   // as EI_Init starts it

		struct Fields
		{
			UFunction* sync = nullptr;
			int shutdown_enabled = -1;
			int sphere_enabled = -1;
			int center = -1;
			int radius = -1;
		};

		struct Count
		{
			int found = 0;
			int eligible = 0;
			int charged = 0;
		};

		// The parameters of the engine's Blueprint timer functions, laid out as their UFunctions expect.
		struct TimerNameParms
		{
			UObject* object = nullptr;
			FString function;
			bool active = false;   // K2_IsTimerActive's return value; not part of K2_ClearTimer
		};
		struct SetTimerParms
		{
			UObject* object = nullptr;
			FString function;
			float time = 0.0f;
			bool looping = false;
			bool max_once_per_frame = false;
			float initial_delay = 0.0f;
			float initial_delay_variance = 0.0f;
			std::uint64_t handle = 0;
		};
		static_assert(offsetof(TimerNameParms, active) == 24);
		static_assert(offsetof(SetTimerParms, time) == 24 && offsetof(SetTimerParms, looping) == 28);
		static_assert(offsetof(SetTimerParms, initial_delay) == 32 && offsetof(SetTimerParms, handle) == 40);

		static FName Name(const wchar_t* text)
		{
			FName result{};
			NativeCall<void, const wchar_t*, EFindName>(&result, "FName.FName(wchar_t*,EFindName)", text, FNAME_Add);
			return result;
		}

		static double Milliseconds(std::chrono::steady_clock::time_point start)
		{
			return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
		}

		template <class T>
		static T Value(UObject* object, int offset)
		{
			return *reinterpret_cast<const T*>(reinterpret_cast<const char*>(object) + offset);
		}

		static UFunction* Function(UClass* cls, const wchar_t* name)
		{
			UFunction* function = cls != nullptr ? cls->FindFunctionByName(Name(name), EIncludeSuperFlag::IncludeSuper) : nullptr;
			if (function == nullptr)
				throw std::runtime_error("the game has no function " + FString(name).ToString());
			return function;
		}

		static int Offset(UClass* cls, const wchar_t* name, int size)
		{
			FProperty* property = cls->FindPropertyByName(Name(name));
			if (property == nullptr || property->ElementSizeField() != size || property->ArrayDimField() != 1)
				throw std::runtime_error("the island's variable " + FString(name).ToString() + " is missing or has changed");
			const int offset = property->Offset_InternalField();
			if (offset < 0 || offset + size > cls->PropertiesSizeField())
				throw std::runtime_error("the island's variable " + FString(name).ToString() + " is out of range");
			return offset;
		}

		// Looked up again whenever the class changes, so nothing is kept from an unloaded map.
		const Fields& Find(ADayCycleManager* clock)
		{
			UClass* cls = clock->ClassPrivateField();
			if (found_for_.Get() == cls && fields_.sync != nullptr)
				return fields_;
			fields_ = {};
			(void)Function(cls, kTimerFunction);
			Fields fields;
			fields.sync = Function(cls, L"EI_SyncSphereActor");
			fields.shutdown_enabled = Offset(cls, L"bElementalShutdownEnabled", sizeof(bool));
			fields.sphere_enabled = Offset(cls, L"EI_SphereEnabled", sizeof(bool));
			fields.center = Offset(cls, L"EI_SphereCenter", sizeof(UE::Math::TVector<double>));
			fields.radius = Offset(cls, L"EI_SphereRadius", sizeof(double));
			(void)ChargeBuff();
			fields_ = fields;
			found_for_ = GetWeakReference(cls);
			return fields_;
		}

		UClass* ChargeBuff()
		{
			UClass* cls = buff_.Get();
			if (cls == nullptr)
			{
				cls = UVictoryCore::BPLoadClass(FString("Blueprint'/Game/Dragontopia/WorldEvents/ElementalIsland/Buff_ElementalCharge.Buff_ElementalCharge'"));
				if (cls == nullptr)
					throw std::runtime_error("the island's charge buff was not found");
				buff_ = GetWeakReference(cls);
			}
			return cls;
		}

		static std::vector<APrimalCharacter*> Inside(ADayCycleManager* clock, const Fields& fields, EServerOctreeGroup::Type group)
		{
			auto center = Value<UE::Math::TVector<double>>(clock, fields.center);
			TSubclassOf<AActor> type(APrimalCharacter::StaticClass());
			TArray<AActor*> found;
			UVictoryCore::ServerOctreeOverlapActorsClass(&found, clock, &center,
				static_cast<float>(Value<double>(clock, fields.radius)), group, &type, true);
			std::vector<APrimalCharacter*> characters;
			characters.reserve(static_cast<std::size_t>(found.Num()));
			for (AActor* actor : found)
				if (actor != nullptr)
					characters.push_back(static_cast<APrimalCharacter*>(actor));
			return characters;
		}

		// EI_IsImmune and the dead check of the game's version.
		static bool CanBeCharged(APrimalCharacter* character)
		{
			static const FName immune = Name(L"ElementalImmune");
			if (character->ActorHasTag(immune))
				return false;
			if (character->IsA(APrimalDinoCharacter::StaticClass()) && !static_cast<APrimalDinoCharacter*>(character)->BPIsTamed())
				return false;
			return !character->IsDeadOrDying();
		}

		// The Blueprint timer nodes have no callable native address, so they go through ProcessEvent.
		static void CallTimerFunction(const wchar_t* name, std::size_t used, std::size_t available, void* parms)
		{
			UClass* library = UKismetSystemLibrary::StaticClass();
			UFunction* function = Function(library, name);
			const auto size = *reinterpret_cast<const std::uint16_t*>(GetAddress(function, "UFunction.ParmsSize"));
			if (size < used || size > available)
				throw std::runtime_error(FString(name).ToString() + " has changed in this game version");
			library->GetDefaultObject(true)->ProcessEvent(function, parms);
		}

		static bool TimerActive(ADayCycleManager* clock)
		{
			TimerNameParms parms;
			parms.object = clock;
			parms.function = FString(kTimerFunction);
			CallTimerFunction(L"K2_IsTimerActive", offsetof(TimerNameParms, active) + sizeof(bool), sizeof(parms), &parms);
			return parms.active;
		}

		static void ClearTimer(ADayCycleManager* clock)
		{
			TimerNameParms parms;
			parms.object = clock;
			parms.function = FString(kTimerFunction);
			CallTimerFunction(L"K2_ClearTimer", offsetof(TimerNameParms, active), sizeof(parms), &parms);
		}

		static void StartTimer(ADayCycleManager* clock)
		{
			SetTimerParms parms;
			parms.object = clock;
			parms.function = FString(kTimerFunction);
			parms.time = kTimerSeconds;
			parms.looping = true;
			CallTimerFunction(L"K2_SetTimer", sizeof(parms), sizeof(parms), &parms);
		}

		bool ready_ = false;
		bool active_ = false;   // the game's timer is stopped and this does its work
		TWeakObjectPtr<ADayCycleManager> clock_;
		TWeakObjectPtr<UClass> found_for_;
		TWeakObjectPtr<UClass> buff_;
		Fields fields_;
		Count last_;
		double last_ms_ = 0.0;
		double longest_ms_ = 0.0;
		double total_ms_ = 0.0;
		long long runs_ = 0;
	};
} // namespace ElementalIslandRepair
