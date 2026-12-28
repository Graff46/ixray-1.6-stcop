//	ai_stalker_vehicle.cpp
//	НПС-пассажир транспорта (CCar).
//
//	Посадка (attach_Vehicle):
//		- занимает свободное место пассажира в машине;
//		- отключает ИИ-передвижение (movement().enable_movement(false));
//		- уничтожает физический character (НПС перестаёт сталкиваться с миром);
//		- отключает анимации (анимации не обновляются, костные колбэки снимаются);
//		- ставит НПС на место пассажира так же, как ГГ: XFORM_машины * трансформ места;
//		- снимает с ГГ позу "сидит за рулём" и держит её на костях НПС.
//
//	Высадка (detach_Vehicle):
//		- возвращает физический character и ставит НПС в точку выхода;
//		- восстанавливает ориентацию, анимации и ИИ-передвижение, чтобы НПС
//		  снова полноценно работал в игровом мире.

#include "stdafx.h"

#include <math.h>

#include "ai_stalker.h"
#include "ai_stalker_impl.h"

#include "../../Car.h"
#include "../../holder_custom.h"
#include "../../CharacterPhysicsSupport.h"
#include "../../PHMovementControl.h"
#include "../../movement_manager.h"
#include "../../stalker_movement_manager_smart_cover.h"
#include "../../stalker_animation_manager.h"
#include "../../Inventory.h"
#include "../../Level.h"
#include "../../Actor.h"
#include "../../../xrCore/EngineExternal.h"

#include "../../../Include/xrRender/Kinematics.h"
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
}

bool CAI_Stalker::attach_Vehicle(CCar* car, u16 seat)
{
	if (!car)
		return false;

	//	НПС-пассажиры отключаются в engine_external.ltx ([gameplay])
	if (EngineExternal()[EEngineExternalGame::EnableNPCCarPassengers] == false)
		return false;

	//	В сетевой игре пассажиры не синхронизируются
	if (!IsGameTypeSingle())
		return false;

	if (m_vehicle)
		return false;		//	НПС уже находится в машине

	if (!g_Alive())
		return false;

	if (seat == u16(-1))
		seat = car->FirstFreePassengerSeat();

	if (!car->CanAttachPassenger(seat))
		return false;

	if (!car->AttachPassenger(this, seat))
		return false;

	m_vehicle		= car;
	m_vehicle_seat	= seat;
	m_vehicle_xform.identity();

	//	1. Если НПС двигался анимационным контроллером - корректно завершаем
	//	   его (destroy_anim_mov_ctrl сам восстановит флаг movement).
	if (animation_movement_controlled())
		destroy_anim_mov_ctrl();

	//	2. Отключаем ИИ-передвижение. Позиция "до посадки" запоминается
	//	   менеджером, поэтому при высадке путь будет перестроен.
	movement().enable_movement		(false);
	movement().set_desirable_speed	(0.f);
	movement().clear_path			();

	//	3. Убираем физический character: пока НПС сидит в машине,
	//	   он не должен ни с чем сталкиваться и "выдавливаться" из салона.
	CCharacterPhysicsSupport* support = character_physics_support();
	CPHMovementControl* movement_control = support ? support->movement() : nullptr;
	if (movement_control && movement_control->CharacterExist())
		movement_control->DestroyCharacter();

	//	Сбрасываем "висящий" урон от столкновений: пока НПС сидит в машине,
	//	он не должен получать урон от старого контакта (см. apply_collision_hit).
	if (movement_control)
		movement_control->gcontact_HealthLost = 0.f;

	//	4. Отключаем анимации: костные колбэки (повороты головы/торса) и
	//	   обновление анимаций в UpdateCL (см. SelectAnimation/UpdateCL).
	animation().remove_bone_callbacks();

	//	Не даём анимации стартовать заново: обнуляем накопленные состояния.
	animation().clear_script_animations();

	//	5. Ставим НПС на место пассажира
	update_VehicleTransform();
	spatial_move();

	//	6. Поза "сидит за рулём". НПС не играет свои анимации (см. SelectAnimation),
	//	поэтому модель оставалась стоять, а анимация ходьбы продолжала
	//	прокручиваться и ноги "дёргались". Копируем позу с ГГ - он в машине
	//	сидит в steering_*_idle - и жёстко фиксируем её на костях НПС.
	vehicle_pose_apply();

	Msg("* [%s]: boarded vehicle [%s], seat %u", cName().c_str(), car->cName().c_str(), u32(seat));
	return true;
}

void CAI_Stalker::release_Vehicle()
{
	if (!m_vehicle)
		return;

	CCar* const car = m_vehicle;

	//	Снимаем позу сидя: кости снова должны считаться из анимаций.
	vehicle_pose_release();

	m_vehicle		= nullptr;
	m_vehicle_seat	= u16(-1);
	m_vehicle_xform.identity();

	car->DetachPassenger(this);
}

void CAI_Stalker::detach_Vehicle()
{
	if (!m_vehicle)
		return;

	CCar* const	car = m_vehicle;
	u16 const	seat = m_vehicle_seat;

	//	Точка и направление выхода считаются до снятия регистрации на машине
	Fvector const exit_position	= car->PassengerExitPosition(seat);
	Fvector const exit_direction = car->PassengerExitDirection(seat);

	car->DetachPassenger(this);

	m_vehicle		= nullptr;
	m_vehicle_seat	= u16(-1);
	m_vehicle_xform.identity();

	CCharacterPhysicsSupport* support = character_physics_support();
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
	float const yaw = direction_yaw(exit_direction, NET_Last.o_model);

	XFORM().identity();
	XFORM().rotateY(yaw);
	XFORM().c.set(exit_position);

	NET_Last.p_pos.set(exit_position);
	sync_VehicleOrientation(yaw);

	//	3. Останавливаем character в точке выхода (позиция уже задана выше)
	if (movement_control && movement_control->CharacterExist())
	{
		movement_control->SetVelocity	(Fvector().set(0.f, 0.f, 0.f));
		movement_control->EnableCharacter();
	}

	//	4. Возвращаем ИИ-передвижение и анимации
	movement().enable_movement		(true);
	movement().set_desirable_speed	(0.f);
	movement().clear_path			();

	//	Позу сидя снимаем до reinit/assign_bone_callbacks, иначе наш callback
	//	(с overwrite) переживёт возврат НПС в мир и модель останется сидеть.
	vehicle_pose_release();

	animation().reinit();
	animation().assign_bone_callbacks();

	//	5. Обновляем позицию в игровом мире (spatial + AI-location)
	spatial_move();

	Msg("* [%s]: left vehicle [%s]", cName().c_str(), car->cName().c_str());
}

void CAI_Stalker::update_VehicleTransform()
{
	if (!m_vehicle)
		return;

	m_vehicle_xform.mul_43(m_vehicle->XFORM(), m_vehicle->PassengerSeatTransform(m_vehicle_seat));
	apply_VehicleTransform();
}

void CAI_Stalker::apply_VehicleTransform()
{
	if (!m_vehicle)
		return;

	XFORM().set(m_vehicle_xform);

	NET_Last.p_pos.set(m_vehicle_xform.c);
	sync_VehicleOrientation(direction_yaw(m_vehicle_xform.k, NET_Last.o_model));

	//	Поза сидя снимается один раз (когда ГГ сядет за руль).
	vehicle_pose_update();
}

void CAI_Stalker::sync_VehicleOrientation(float yaw)
{
	//	Синхронизируем "сетевые"/АИ-ориентации, чтобы базовый UpdateCL и
	//	повороты головы не пытались развернуть НПС относительно машины.
	NET_Last.o_model		= yaw;
	NET_Last.o_torso.yaw	= yaw;
	NET_Last.o_torso.pitch	= 0.f;

	movement().m_body.current.yaw	= yaw;
	movement().m_body.target.yaw	= yaw;
	movement().m_body.current.pitch	= 0.f;
	movement().m_body.target.pitch	= 0.f;

	movement().m_head.current.yaw	= yaw;
	movement().m_head.target.yaw	= yaw;
	movement().m_head.current.pitch	= 0.f;
	movement().m_head.target.pitch	= 0.f;
}

//////////////////////////////////////////////////////////////////////////
//	Поза "сидит за рулём"
//////////////////////////////////////////////////////////////////////////
//	ГГ, сидя в машине, играет steering_torso_idle и steering_legs_idle
//	(см. CActor::attach_Vehicle в ActorVehicle.cpp). Эти движения есть только
//	в наборе анимаций модели ГГ (actors\stalker_hero\stalker_hero_1.ogf), у
//	моделей НПС их нет - проиграть их НПС нельзя.
//
//	Поэтому поза не проигрывается, а один раз КОПИРУЕТСЯ: скелет у всех
//	моделей сталкеров один и тот же (bip01_*), поэтому матрицы костей в
//	пространстве модели совпадают. Мы снимаем позу ГГ (он сидит в
//	steering_*_idle) и записываем её в кости НПС через костные callback'и с
//	флагом overwrite:
//		- анимации самого НПС на эти кости не влияют, поэтому ноги не
//		  "дёргаются" при движении машины;
//		- поза статичная: НПС просто сидит и НЕ повторяет вращение руля,
//		  когда ГГ поворачивает (CActor::steer_Vehicle подменяет торс на
//		  steering_torso_ls/rs).

namespace vehicle_pose
{
	//	Параметр callback'а - матрица кости в пространстве модели.
	void _BCL bone_callback(CBoneInstance* bone)
	{
		Fmatrix* const target = static_cast<Fmatrix*>(bone->callback_param());
		if (!target)
			return;

		bone->mTransform.set(*target);
	}

	//	Источник позы - ГГ, сидящий в транспорте. Если ГГ не в машине,
	//	копировать нечего.
	IKinematics* source()
	{
		CActor* const actor = Actor();
		if (!actor || !actor->g_Alive() || !actor->Holder())
			return nullptr;

		return actor->Visual() ? actor->Visual()->dcast_PKinematics() : nullptr;
	}

	//	Резервный вариант (ГГ не в транспорте): пробуем проиграть те же
	//	движения, что играет ГГ. Если в наборе анимаций модели НПС их нет,
	//	ID_Cycle_Safe вернёт пустой MotionID и ничего не произойдёт.
	void fallback_cycle(IKinematicsAnimated* kinematics, LPCSTR name)
	{
		if (!kinematics || !name)
			return;

		MotionID const motion = kinematics->ID_Cycle_Safe(name);
		if (!motion)
			return;

		kinematics->PlayCycle(motion);
	}
}

void CAI_Stalker::vehicle_pose_apply()
{
	vehicle_pose_release();

	if (!vehicle_pose::source())
	{
		//	ГГ не в транспорте - копировать позу не с кого.
		vehicle_pose_fallback();
		return;
	}

	//	Машина сначала сажает ГГ (CCar::attach_Actor), и только потом
	//	CActor::attach_Vehicle включает steering_*_idle. Снимаем позу с задержкой,
	//	чтобы анимация посадки успела смешаться с steering_*_idle.
	m_vehicle_pose_capture = Device.dwTimeGlobal + 400;
}

void CAI_Stalker::vehicle_pose_update()
{
	if (!m_vehicle_pose_capture)
		return;

	if (Device.dwTimeGlobal < m_vehicle_pose_capture)
		return;

	if (!vehicle_pose_capture())
	{
		//	ГГ всё ещё не в машине - попробуем позже.
		m_vehicle_pose_capture = Device.dwTimeGlobal + 500;
		return;
	}

	//	Поза снята и держится на костях НПС - больше делать нечего.
	m_vehicle_pose_capture = 0;
}

bool CAI_Stalker::vehicle_pose_capture()
{
	IKinematics* const destination = Visual() ? Visual()->dcast_PKinematics() : nullptr;
	if (!destination)
		return false;

	IKinematics* const source = vehicle_pose::source();
	if (!source)
		return false;

	u16 const bone_count = destination->LL_BoneCount();
	if (!bone_count)
		return false;

	IKinematics::accel* const bones = destination->LL_Bones();
	if (!bones)
		return false;

	//	Гарантируем свежую позу ГГ: его кости считаются в кадре рендера,
	//	иначе можно зафиксировать на НПС устаревшую (стоячую) позу.
	source->CalculateBones(TRUE);

	//	Массив позы фиксируем по размеру ДО назначения callback'ов:
	//	перевыделение памяти сделало бы невалидными callback_param.
	m_vehicle_pose_bones.assign(bone_count, Fidentity);
	m_vehicle_pose_ids.clear();
	m_vehicle_pose_ids.reserve(bone_count);

	IKinematics::accel::const_iterator I = bones->begin();
	IKinematics::accel::const_iterator const E = bones->end();
	for (; I != E; ++I)
	{
		u16 const bone_id = I->second;
		if (bone_id >= bone_count)
			continue;

		//	Кости сопоставляются по имени: порядок костей в моделях ГГ и НПС
		//	может отличаться.
		u16 const source_id = source->LL_BoneID(I->first);
		if (source_id == BI_NONE)
			continue;

		m_vehicle_pose_bones[bone_id].set(source->LL_GetBoneInstance(source_id).mTransform);
		destination->LL_GetBoneInstance(bone_id).set_callback(bctCustom, &vehicle_pose::bone_callback, &m_vehicle_pose_bones[bone_id], TRUE);

		m_vehicle_pose_ids.push_back(bone_id);
	}

	if (m_vehicle_pose_ids.empty())
	{
		m_vehicle_pose_bones.clear();
		return false;
	}

	destination->CalculateBones_Invalidate();
	return true;
}

void CAI_Stalker::vehicle_pose_release()
{
	m_vehicle_pose_capture = 0;

	IKinematics* const kinematics = Visual() ? Visual()->dcast_PKinematics() : nullptr;
	if (kinematics && !m_vehicle_pose_ids.empty())
	{
		for (u32 i = 0, n = (u32)m_vehicle_pose_ids.size(); i < n; ++i)
			kinematics->LL_GetBoneInstance(m_vehicle_pose_ids[i]).reset_callback();

		kinematics->CalculateBones_Invalidate();
	}

	m_vehicle_pose_ids.clear();
	m_vehicle_pose_bones.clear();
}

void CAI_Stalker::vehicle_pose_fallback()
{
	IKinematicsAnimated* const kinematics = Visual() ? Visual()->dcast_PKinematicsAnimated() : nullptr;
	if (!kinematics)
		return;

	vehicle_pose::fallback_cycle(kinematics, "steering_legs_idle");
	vehicle_pose::fallback_cycle(kinematics, "steering_torso_idle");
}
