//	stalker_vehicle_seat.cpp
//	НПС на месте пассажира в машине - см. stalker_vehicle_seat.h.
//
//	Посадка:
//		- занимает свободное место пассажира в машине;
//		- отключает ИИ-передвижение (movement().enable_movement(false));
//		- уничтожает физический character (НПС перестаёт сталкиваться с миром);
//		- отключает анимации (анимации не обновляются, костные колбэки снимаются);
//		- ставит НПС на место пассажира так же, как ГГ: XFORM_машины * трансформ места;
//		- снимает с ГГ позу "сидит за рулём" и держит её на костях НПС.
//
//	Высадка:
//		- возвращает физический character и ставит НПС в точку выхода;
//		- восстанавливает ориентацию, анимации и ИИ-передвижение, чтобы НПС
//		  снова полноценно работал в игровом мире.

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

	//	4. Отключаем анимации: костные колбэки (повороты головы/торса) и
	//	   обновление анимаций в UpdateCL (см. SelectAnimation/UpdateCL).
	stalker.animation().remove_bone_callbacks();

	//	Не даём анимации стартовать заново: обнуляем накопленные состояния.
	stalker.animation().clear_script_animations();

	//	5. Ставим НПС на место пассажира
	update_transform(stalker);
	stalker.spatial_move();

	//	6. Поза "сидит за рулём". НПС не играет свои анимации (см.
	//	   SelectAnimation), поэтому модель оставалась стоять, а анимация
	//	   ходьбы продолжала прокручиваться и ноги "дёргались". Поза с ГГ
	//	   снимается один раз и жёстко держится на костях НПС.
	pose_apply(stalker);

	Msg("* [%s]: boarded vehicle [%s], seat %u", stalker.cName().c_str(), car->cName().c_str(), u32(seat));
	return true;
}

void CStalkerVehicleSeat::release(CAI_Stalker& stalker)
{
	if (!m_car)
		return;

	CCar* const car = m_car;

	//	Снимаем позу сидя: кости снова должны считаться из анимаций.
	pose_release(stalker);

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

	//	Позу сидя снимаем до reinit/assign_bone_callbacks, иначе наш callback
	//	(с overwrite) переживёт возврат НПС в мир и модель останется сидеть.
	pose_release(stalker);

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

	//	Поза сидя снимается один раз (когда ГГ сядет за руль).
	pose_update(stalker);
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
//	ГГ, сидя в машине, играет steering_torso_idle и steering_legs_idle
//	(см. CActor::attach_Vehicle в ActorVehicle.cpp и CActor::steer_Vehicle в
//	ActorAnimation.cpp).
//
//	Дальше два пути, в порядке предпочтения:
//
//	1. Родные анимации модели НПС (pose_play_native). Если в наборе анимаций
//	   НПС есть те же steering_*_idle, мы просто проигрываем их - так же, как
//	   это делает ГГ за рулём. Ничего больше не нужно: позу считает обычная
//	   анимация, а вращение руля НПС не повторяет, потому что
//	   steering_torso_ls/rs здесь никто не проигрывает.
//	   MotionID привязан к набору анимаций конкретной модели, поэтому ID из
//	   m_vehicle_anims ГГ напрямую использовать нельзя - движения ищутся по
//	   именам в наборе самого НПС.
//
//	2. Копия позы ГГ. Если таких анимаций в модели НПС нет, поза один раз
//	   КОПИРУЕТСЯ: скелет у всех моделей сталкеров один и тот же (bip01_*),
//	   поэтому матрицы костей в пространстве модели совпадают. Мы снимаем
//	   позу ГГ (он сидит в steering_*_idle) и записываем её в кости НПС через
//	   костные callback'и с флагом overwrite:
//		- анимации самого НПС на эти кости не влияют, поэтому ноги не
//		  "дёргаются" при движении машины;
//		- поза статичная: НПС просто сидит и НЕ повторяет вращение руля,
//		  когда ГГ поворачивает (CActor::steer_Vehicle подменяет торс на
//		  steering_torso_ls/rs).

bool CStalkerVehicleSeat::pose_play_native(CAI_Stalker& stalker)
{
	IKinematicsAnimated* const kinematics = stalker.Visual() ? stalker.Visual()->dcast_PKinematicsAnimated() : nullptr;
	if (!kinematics)
		return false;

	//	Имена движений ищем в наборе анимаций самого НПС: MotionID из
	//	m_vehicle_anims ГГ принадлежит другому визуалу и здесь невалиден.
	MotionID const legs	= kinematics->ID_Cycle_Safe("steering_legs_idle");
	MotionID const torso	= kinematics->ID_Cycle_Safe("steering_torso_idle");

	if (!legs || !torso)
	{
		//	В наборе анимаций модели НПС таких движений нет.
		return false;
	}

	//	PlayCycle сам определяет партицию по описанию движения и закрывает
	//	старые циклы этой партиции (bMixIn = FALSE), поэтому прежняя анимация
	//	(например, ходьба, из-за которой ноги "дёргались") больше не играет.
	kinematics->PlayCycle(legs, FALSE);
	kinematics->PlayCycle(torso, FALSE);

	Msg("* [%s]: seated pose from native steering_*_idle animations", stalker.cName().c_str());
	return true;
}

void CStalkerVehicleSeat::pose_apply(CAI_Stalker& stalker)
{
	pose_release(stalker);

	//	1. Если модель НПС умеет steering_*_idle - просто проигрываем их.
	if (pose_play_native(stalker))
		return;

	//	2. Иначе копируем позу ГГ (см. ниже).
	if (!vehicle_pose::source())
	{
		//	ГГ не в транспорте - копировать позу не с кого: НПС останется в
		//	своей обычной позе. Если ГГ сядет за руль позже, поза всё равно
		//	будет снята (см. pose_update).
		Msg("* [%s]: no seated pose yet (actor is not in a vehicle)", stalker.cName().c_str());
		return;
	}

	//	Машина сначала сажает ГГ (CCar::attach_Actor), и только потом
	//	CActor::attach_Vehicle включает steering_*_idle. Снимаем позу с задержкой,
	//	чтобы анимация посадки успела смешаться с steering_*_idle.
	m_pose_capture = Device.dwTimeGlobal + 400;
}

void CStalkerVehicleSeat::pose_update(CAI_Stalker& stalker)
{
	if (!m_pose_capture)
		return;

	if (Device.dwTimeGlobal < m_pose_capture)
		return;

	if (!pose_capture(stalker))
	{
		//	ГГ всё ещё не в машине - попробуем позже.
		m_pose_capture = Device.dwTimeGlobal + 500;
		return;
	}

	//	Поза снята и держится на костях НПС - больше делать нечего.
	m_pose_capture = 0;
}

bool CStalkerVehicleSeat::pose_capture(CAI_Stalker& stalker)
{
	IKinematics* const destination = stalker.Visual() ? stalker.Visual()->dcast_PKinematics() : nullptr;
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
	m_pose_bones.assign(bone_count, Fidentity);
	m_pose_ids.clear();
	m_pose_ids.reserve(bone_count);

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

		m_pose_bones[bone_id].set(source->LL_GetBoneInstance(source_id).mTransform);
		destination->LL_GetBoneInstance(bone_id).set_callback(bctCustom, &vehicle_pose::bone_callback, &m_pose_bones[bone_id], TRUE);

		m_pose_ids.push_back(bone_id);
	}

	if (m_pose_ids.empty())
	{
		m_pose_bones.clear();
		return false;
	}

	destination->CalculateBones_Invalidate();

	Msg("* [%s]: seated pose copied from the actor (%u bones)", stalker.cName().c_str(), u32(m_pose_ids.size()));
	return true;
}

void CStalkerVehicleSeat::pose_release(CAI_Stalker& stalker)
{
	m_pose_capture = 0;

	IKinematics* const kinematics = stalker.Visual() ? stalker.Visual()->dcast_PKinematics() : nullptr;
	if (kinematics && !m_pose_ids.empty())
	{
		for (u32 i = 0, n = (u32)m_pose_ids.size(); i < n; ++i)
			kinematics->LL_GetBoneInstance(m_pose_ids[i]).reset_callback();

		kinematics->CalculateBones_Invalidate();
	}

	m_pose_ids.clear();
	m_pose_bones.clear();
}

