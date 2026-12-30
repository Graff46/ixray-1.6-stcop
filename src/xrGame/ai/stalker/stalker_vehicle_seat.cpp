//////////////////////////////////////////////////////////////////////////
//	stalker_vehicle_seat.cpp
//	НПС на месте пассажира в машине - см. stalker_vehicle_seat.h.
//
//	Посадка:
//		- занимает свободное место пассажира в машине;
//		- отключает ИИ-передвижение (movement().enable_movement(false));
//		- уничтожает физический character (НПС перестаёт сталкиваться с миром);
//		- проигрывает позу "сидит за рулём" (steering_*_idle) и отключает
//		  анимационный менеджер НПС, чтобы он её не перебивал;
//		- ставит НПС на место пассажира так же, как ГГ: XFORM_машины * трансформ места.
//
//	Высадка:
//		- возвращает физический character и ставит НПС в точку выхода;
//		- восстанавливает ориентацию, анимации и ИИ-передвижение, чтобы НПС
//		  снова полноценно работал в игровом мире.
//////////////////////////////////////////////////////////////////////////

#include "stdafx.h"

#include <math.h>

#include "stalker_vehicle_seat.h"
#include "ai_stalker.h"
#include "ai_stalker_impl.h"

#include "../../Car.h"
#include "../../holder_custom.h"
#include "../../CharacterPhysicsSupport.h"
#include "../../PHMovementControl.h"
#include "../../movement_manager.h"
#include "../../stalker_movement_manager_smart_cover.h"
#include "../../stalker_animation_manager.h"
#include "../../Level.h"
#include "../../Actor.h"
#include "../../../xrCore/EngineExternal.h"

#include "../../../Include/xrRender/KinematicsAnimated.h"

namespace
{
	//	Yaw модели по направлению "вперёд" (без наклона).
	float direction_yaw(const Fvector& direction, float fallback)
	{
		Fvector flat;
		flat.set(direction);
		flat.y = 0.f;

		if (flat.square_magnitude() <= EPS_L)
			return fallback;

		flat.normalize_safe();
		return atan2f(flat.x, flat.z);
	}

	//	Движения позы "сидит за рулём" (те же, что играет ГГ) и их партиции.
	LPCSTR	const seated_motions[]		= { "steering_legs_idle",	"steering_torso_idle" };
	LPCSTR	const seated_partitions[]	= { "legs",					"torso" };
	constexpr u32 SEATED_MOTIONS_COUNT = sizeof(seated_motions) / sizeof(seated_motions[0]);

	//	Путь OMF-контейнера без расширения: ProcessOmfFiles сам добавляет ".omf".
	bool omf_path_without_extension(const shared_motions& motions, string_path& result)
	{
		result[0] = 0;

		LPCSTR const id = *motions.id();
		if (!id || !id[0])
			return false;

		xr_strcpy(result, id);

		u32 const length = xr_strlen(result);
		if (length <= 4 || 0 != _stricmp(result + length - 4, ".omf"))
			return false;	//	движения лежат не в OMF - подселить нельзя

		result[length - 4] = 0;
		return true;
	}

	//	Движение должно попадать на ту же партицию, что и в модели-источнике:
	//	LL_PlayCycle берёт кости партиции с этим номером из m_Partition модели
	//	НПС, и при другом порядке партиций анимировались бы не те кости.
	bool part_matches(IKinematicsAnimated* kinematics, MotionID motion, LPCSTR part_name)
	{
		CMotionDef* const def = kinematics->LL_GetMotionDef(motion);
		if (!def)
			return false;

		u16 const part = kinematics->LL_PartID(part_name);
		return (part != BI_NONE) && (part == def->bone_or_part);
	}
}

bool CStalkerVehicleSeat::attach(CAI_Stalker& stalker, CCar* car, u16 seat)
{
	if (!car)
		return false;

	//	НПС-пассажиры отключаются в engine_external.ltx ([gameplay])
	if (EngineExternal()[EEngineExternalGame::EnableNPCCarPassengers] == false)
		return false;

	//	В сетевой игре пассажиры не синхронизируются
	if (!IsGameTypeSingle())
		return false;

	if (m_car)
		return false;		//	НПС уже находится в машине

	if (!stalker.g_Alive())
		return false;

	CCarPassengers& passengers = car->Passengers();

	if (seat == u16(-1))
		seat = passengers.FirstFree();

	if (!passengers.CanAttach(seat))
		return false;

	if (!passengers.Attach(&stalker, seat))
		return false;

	m_car	= car;
	m_seat	= seat;
	m_xform.identity();

	//	1. Если НПС двигался анимационным контроллером - корректно завершаем
	//	   его (destroy_anim_mov_ctrl сам восстановит флаг movement).
	if (stalker.animation_movement_controlled())
		stalker.destroy_anim_mov_ctrl();

	//	2. Отключаем ИИ-передвижение. Позиция "до посадки" запоминается
	//	   менеджером, поэтому при высадке путь будет перестроен.
	stalker.movement().enable_movement		(false);
	stalker.movement().set_desirable_speed	(0.f);
	stalker.movement().clear_path			();

	//	3. Убираем физический character: пока НПС сидит в машине,
	//	   он не должен ни с чем сталкиваться и "выдавливаться" из салона.
	CCharacterPhysicsSupport* support = stalker.character_physics_support();
	CPHMovementControl* movement_control = support ? support->movement() : nullptr;
	if (movement_control && movement_control->CharacterExist())
		movement_control->DestroyCharacter();

	//	Сбрасываем "висящий" урон от столкновений: пока НПС сидит в машине,
	//	он не должен получать урон от старого контакта (см. apply_collision_hit).
	if (movement_control)
		movement_control->gcontact_HealthLost = 0.f;

	//	4. Отключаем анимационный менеджер НПС: костные колбэки (повороты
	//	   головы/торса) снимаются, а SelectAnimation в машине ничего не
	//	   обновляет - иначе он каждый кадр перебивал бы позу сидя.
	stalker.animation().remove_bone_callbacks();
	stalker.animation().clear_script_animations();

	//	5. Ставим НПС на место пассажира
	update_transform(stalker);
	stalker.spatial_move();

	//	6. Поза "сидит за рулём" - те же steering_*_idle, что играет ГГ
	//	   (см. CActor::attach_Vehicle в ActorVehicle.cpp).
	play_seated_animations(stalker);

	Msg("* [%s]: boarded vehicle [%s], seat %u", stalker.cName().c_str(), car->cName().c_str(), u32(seat));
	return true;
}

void CStalkerVehicleSeat::release(CAI_Stalker& stalker)
{
	if (!m_car)
		return;

	CCar* const car = m_car;

	reset();

	car->Passengers().Detach(&stalker);
}

void CStalkerVehicleSeat::detach(CAI_Stalker& stalker)
{
	if (!m_car)
		return;

	CCar* const	car		= m_car;
	u16 const	seat	= m_seat;

	//	Точка и направление выхода считаются до снятия регистрации на машине
	Fvector const exit_position		= car->Passengers().ExitPosition(seat);
	Fvector const exit_direction	= car->Passengers().ExitDirection(seat);

	car->Passengers().Detach(&stalker);

	reset();

	CCharacterPhysicsSupport* support = stalker.character_physics_support();
	CPHMovementControl* movement_control = support ? support->movement() : nullptr;

	//	1. Возвращаем НПС в игровой мир: физический character.
	//	Сначала переносим внутреннюю позицию в точку выхода - бокс персонажа
	//	создаётся именно там (а не в точке, где НПС садился в машину).
	if (movement_control)
		movement_control->SetPosition(exit_position);

	if (movement_control && !movement_control->CharacterExist())
	{
		if (!movement_control->ActivateBoxDynamic(0))
		{
			//	Страховка: бокс не активировался (например, из-за препятствия
			//	в точке выхода) - создаём character принудительно, чтобы НПС
			//	не остался без физики.
			movement_control->CreateCharacter();
			movement_control->EnableCharacter();
		}
	}

	//	2. Ориентация: разворачиваем НПС по направлению выхода. Трансформ
	//	собираем с нуля, чтобы с НПС не остались крен/тангаж машины.
	float const yaw = direction_yaw(exit_direction, stalker.NET_Last.o_model);

	stalker.XFORM().identity();
	stalker.XFORM().rotateY(yaw);
	stalker.XFORM().c.set(exit_position);

	stalker.NET_Last.p_pos.set(exit_position);
	sync_orientation(stalker, yaw);

	//	3. Останавливаем character в точке выхода (позиция уже задана выше)
	if (movement_control && movement_control->CharacterExist())
	{
		movement_control->SetVelocity	(Fvector().set(0.f, 0.f, 0.f));
		movement_control->EnableCharacter();
	}

	//	4. Возвращаем ИИ-передвижение и анимации
	stalker.movement().enable_movement		(true);
	stalker.movement().set_desirable_speed	(0.f);
	stalker.movement().clear_path			();

	//	Позу сидя останавливаем до reinit/assign_bone_callbacks, иначе НПС
	//	на мгновение останется сидеть уже вне машины.
	stop_seated_animations(stalker);

	stalker.animation().reinit();
	stalker.animation().assign_bone_callbacks();

	//	5. Обновляем позицию в игровом мире (spatial + AI-location)
	stalker.spatial_move();

	Msg("* [%s]: left vehicle [%s]", stalker.cName().c_str(), car->cName().c_str());
}

void CStalkerVehicleSeat::update_transform(CAI_Stalker& stalker)
{
	if (!m_car)
		return;

	m_xform.mul_43(m_car->XFORM(), m_car->Passengers().SeatTransform(m_seat));
	apply_transform(stalker);

	stalker.NET_Last.p_pos.set(m_xform.c);
	sync_orientation(stalker, direction_yaw(m_xform.k, stalker.NET_Last.o_model));
}

void CStalkerVehicleSeat::apply_transform(CAI_Stalker& stalker)
{
	if (!m_car)
		return;

	stalker.XFORM().set(m_xform);
}

void CStalkerVehicleSeat::sync_orientation(CAI_Stalker& stalker, float yaw)
{
	//	Синхронизируем "сетевые"/АИ-ориентации, чтобы базовый UpdateCL и
	//	повороты головы не пытались развернуть НПС относительно машины.
	stalker.NET_Last.o_model		= yaw;
	stalker.NET_Last.o_torso.yaw	= yaw;
	stalker.NET_Last.o_torso.pitch	= 0.f;

	stalker.movement().m_body.current.yaw	= yaw;
	stalker.movement().m_body.target.yaw	= yaw;
	stalker.movement().m_body.current.pitch	= 0.f;
	stalker.movement().m_body.target.pitch	= 0.f;

	stalker.movement().m_head.current.yaw	= yaw;
	stalker.movement().m_head.target.yaw	= yaw;
	stalker.movement().m_head.current.pitch	= 0.f;
	stalker.movement().m_head.target.pitch	= 0.f;
}

void CStalkerVehicleSeat::reset()
{
	m_car	= nullptr;
	m_seat	= u16(-1);
	m_xform.identity();
}

//////////////////////////////////////////////////////////////////////////
//	Поза "сидит за рулём"
//////////////////////////////////////////////////////////////////////////
//	ГГ за рулём проигрывает steering_legs_idle и steering_torso_idle
//	(см. CActor::attach_Vehicle в ActorVehicle.cpp). Делаем ровно то же самое
//	для НПС: движения ищутся по именам в наборе анимаций самой модели НПС
//	(MotionID из m_vehicle_anims ГГ принадлежит другому визуалу и здесь
//	невалиден), и проигрываются на её кинематике.
//
//	Если в модели НПС этих движений нет, в её набор анимаций подселяется
//	OMF-контейнер модели ГГ (append_motion_from_path). Контейнер уже загружен
//	движком, поэтому файл не перечитывается: добавится лишь ссылка на него, а
//	bone_motions пересоберутся по именам костей НПС. Движения в контейнере
//	адресуются по именам костей, поэтому на одинаковом скелете (bip01_*)
//	анимация ГГ ложится на модель НПС корректно.
//
//	PlayCycle сам определяет партицию по описанию движения и при bMixIn = FALSE
//	закрывает старые циклы этой партиции, поэтому прежняя ходьба (из-за которой
//	ноги "дёргались") больше не играет. steering_torso_ls/rs (поворот руля ГГ)
//	для НПС никто не проигрывает, поэтому руль пассажир не повторяет.
//
//	Треки обновляются сами: CKinematics::CalculateBones -> OnCalculateBones ->
//	UpdateTracks. Анимационный менеджер НПС в машине не работает (см.
//	CAI_Stalker::SelectAnimation), поэтому позу он не перебивает.

namespace
{
bool find_seated_motions(CAI_Stalker& stalker, MotionID& legs, MotionID& torso)
{
	IKinematicsAnimated* const kinematics = stalker.Visual() ? stalker.Visual()->dcast_PKinematicsAnimated() : nullptr;
	if (!kinematics)
		return false;

	legs	= kinematics->ID_Cycle_Safe(seated_motions[0]);
	torso	= kinematics->ID_Cycle_Safe(seated_motions[1]);

	if (!legs || !torso)
		return false;

	if (!part_matches(kinematics, legs, seated_partitions[0]) || !part_matches(kinematics, torso, seated_partitions[1]))
	{
		Msg("! [%s]: steering_*_idle motions do not match the model partitions - seated pose skipped", stalker.cName().c_str());
		return false;
	}

	return true;
}

bool adopt_actor_motions(CAI_Stalker& stalker)
{
	CActor* const actor = Actor();
	if (!actor || !actor->Visual())
		return false;

	IKinematicsAnimated* const source		= actor->Visual()->dcast_PKinematicsAnimated();
	IKinematicsAnimated* const destination	= stalker.Visual() ? stalker.Visual()->dcast_PKinematicsAnimated() : nullptr;
	if (!source || !destination)
		return false;

	//	Ищем, в каком OMF-контейнере модели ГГ лежат нужные движения.
	u16 adopted[SEATED_MOTIONS_COUNT] = {};
	u32 adopted_count = 0;

	for (u32 i = 0; i < SEATED_MOTIONS_COUNT; ++i)
	{
		MotionID const motion = source->ID_Cycle_Safe(seated_motions[i]);
		if (!motion)
			continue;

		u16 const slot = motion.slot;

		bool already = false;
		for (u32 j = 0; j < adopted_count; ++j)
			already = already || (adopted[j] == slot);

		if (already)
			continue;

		string_path omf;
		if (!omf_path_without_extension(source->LL_MotionsSlot(slot), omf))
			continue;

		//	Контейнер уже загружен движком (его грузила модель ГГ), поэтому
		//	append_motion_from_path не читает файл, а добавляет ссылку в набор
		//	анимаций НПС и пересобирает bone_motions по именам костей НПС.
		destination->append_motion_from_path(stalker.cName().c_str(), omf);

		adopted[adopted_count++] = slot;
	}

	if (!adopted_count)
		return false;

	Msg("* [%s]: adopted the actor's motion container for the seated pose", stalker.cName().c_str());
	return true;
}
}	//	namespace

void CStalkerVehicleSeat::play_seated_animations(CAI_Stalker& stalker)
{
	MotionID legs, torso;

	if (!find_seated_motions(stalker, legs, torso))
	{
		//	В наборе анимаций модели НПС нужных движений нет - подселяем
		//	контейнер движений модели ГГ (скелет у сталкеров один и тот же).
		stalker.animation().reinit();

		if (!adopt_actor_motions(stalker) || !find_seated_motions(stalker, legs, torso))
		{
			Msg("! [%s]: no steering_*_idle motions for the seated pose - NPC will stand on the seat", stalker.cName().c_str());
			return;
		}
	}

	IKinematicsAnimated* const kinematics = stalker.Visual() ? stalker.Visual()->dcast_PKinematicsAnimated() : nullptr;
	if (!kinematics)
		return;

	//	Как у ГГ в CActor::attach_Vehicle: PlayCycle сам определяет партицию по
	//	описанию движения и при bMixIn = FALSE закрывает старые циклы партиции,
	//	поэтому прежняя ходьба больше не играет.
	kinematics->PlayCycle(legs,	FALSE);
	kinematics->PlayCycle(torso,	FALSE);
}

void CStalkerVehicleSeat::stop_seated_animations(CAI_Stalker& stalker)
{
	IKinematicsAnimated* const kinematics = stalker.Visual() ? stalker.Visual()->dcast_PKinematicsAnimated() : nullptr;
	if (!kinematics)
		return;

	for (u32 i = 0; i < sizeof(seated_partitions) / sizeof(seated_partitions[0]); ++i)
	{
		u16 const part = kinematics->LL_PartID(seated_partitions[i]);
		if (part != BI_NONE)
			kinematics->LL_CloseCycle(part);
	}
}
