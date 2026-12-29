//////////////////////////////////////////////////////////////////////////
//	stalker_vehicle_seat.h
//	НПС на месте пассажира в машине (CCar).
//////////////////////////////////////////////////////////////////////////
//	Класс держит всё состояние "НПС в транспорте": машину и место, мировой
//	трансформ места и позу "сидит за рулём" (родные steering_*_idle модели
//	НПС, а если их в наборе нет - поза, снятая с ГГ).
//	CAI_Stalker только владеет этим объектом и вызывает его из UpdateCL и
//	из хуков net_Destroy/Die, а внешние вызовы (скрипты, машина) идут через
//	тонкие обёртки CAI_Stalker::attach_Vehicle/detach_Vehicle/...
//////////////////////////////////////////////////////////////////////////

#pragma once

class CCar;
class CAI_Stalker;

class CStalkerVehicleSeat
{
public:
	//	Посадка на первое свободное место (seat == u16(-1)) или на заданное.
	bool			attach			(CAI_Stalker& stalker, CCar* car, u16 seat = u16(-1));
	//	Высадка: НПС возвращается в игровой мир (физика, движение, анимации).
	void			detach			(CAI_Stalker& stalker);
	//	Только снять регистрацию на машине, без восстановления НПС
	//	(используется при уничтожении НПС).
	void			release			(CAI_Stalker& stalker);

	//	Пересчитать мировой трансформ места и поставить на него НПС.
	void			update_transform(CAI_Stalker& stalker);
	//	Поставить НПС на уже сохранённый трансформ места (без пересчёта).
	void			apply_transform	(CAI_Stalker& stalker);

	IC	bool		active			() const	{ return (m_car != nullptr); }
	IC	CCar*		car				() const	{ return m_car; }
	IC	u16			seat			() const	{ return m_seat; }

private:
	//	Поза "сидит за рулём" (см. stalker_vehicle_seat.cpp):
	//	сначала пробуем родные анимации модели НПС (steering_*_idle), а если их
	//	в наборе нет - копируем позу ГГ.
	void			pose_apply		(CAI_Stalker& stalker);
	bool			pose_play_native(CAI_Stalker& stalker);
	void			pose_update		(CAI_Stalker& stalker);
	bool			pose_capture	(CAI_Stalker& stalker);
	void			pose_release	(CAI_Stalker& stalker);

	//	Синхронизация "сетевых"/АИ-ориентаций НПС с машиной
	void			sync_orientation(CAI_Stalker& stalker, float yaw);
	void			reset			();

private:
	CCar*				m_car			= nullptr;		// машина, в которой сидит НПС
	u16					m_seat			= u16(-1);		// индекс места пассажира
	Fmatrix				m_xform;						// мировой трансформ места (машина * кость)

	//	Копия позы ГГ (резервный путь, если у модели НПС нет steering_*_idle):
	//	один раз снятая поза, которая держится на костях НПС костными
	//	callback'ами с overwrite (анимации НПС на эти кости не влияют).
	xr_vector<Fmatrix>	m_pose_bones;					// поза (по индексу кости)
	xr_vector<u16>		m_pose_ids;						// кости НПС с нашим callback
	u32					m_pose_capture	= 0;			// 0 - не ждём; иначе время снятия позы
};
