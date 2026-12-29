#pragma once

class CCar;
class CGameObject;

//	НПС-пассажиры машины (CCar).
//
//	Класс держит всё, что связано с пассажирами: список мест, посадку/высадку,
//	трансформы мест и точки выхода. Сама CCar только владеет этим объектом и
//	вызывает его из net_Spawn/net_Destroy/attach_Actor/VisualUpdate.
//
//	Позиция НПС считается так же, как позиция ГГ: берётся трансформ места
//	(кости) внутри модели машины и умножается на XFORM машины.
//	Список мест задаётся в car_definition модели:
//		passenger_places = seat_right, seat_back_left	; список костей
//		passenger_place	 = seat_right					; одно место
//	Если ключи не заданы, место ищется автоматически как "напарник" кости
//	водителя (driver_place = seat_left -> seat_right).
class CCarPassengers
{
public:
	//	Место пассажира
	struct SSeat
	{
		shared_str		bone_name;				// кость места в модели машины (может быть пустой)
		Fmatrix			xform;					// трансформ места в координатах машины
		CGameObject*	occupant = nullptr;		// НПС, который занимает место

		SSeat() { xform.identity(); }
	};

public:
	explicit			CCarPassengers	(CCar* car = nullptr) : m_car(car) {}

	//	Список мест пересобирается под текущую модель машины
	void				Reset			();

	u16					Count			();
	bool				Occupied		(u16 seat);
	CGameObject*		Passenger		(u16 seat);
	u16					SeatOf			(CGameObject* npc);
	u16					FirstFree		();
	bool				CanAttach		(u16 seat);
	bool				Attach			(CGameObject* npc, u16 seat);
	void				Detach			(CGameObject* npc);
	//	Высадить всех пассажиров (НПС возвращаются в игровой мир)
	void				DetachAll		();
	//	Снять регистрацию пассажиров без восстановления НПС в мире
	//	(используется при уничтожении машины).
	void				ReleaseAll		();

	Fmatrix				SeatTransform	(u16 seat);
	Fvector				ExitPosition	(u16 seat);
	Fvector				ExitDirection	(u16 seat);

	//	Перенести пассажиров на их места (вызывается после обновления
	//	трансформа машины, чтобы НПС не отставали от неё на кадр).
	void				Update			();
	//	Посадить на свободные места стоящих рядом "своих" НПС
	//	(вызывается при посадке ГГ; отключается в engine_external.ltx ->
	//	[gameplay]:EnableNPCCarPassengers).
	bool				BoardNearby		();

private:
	void				Init				();
	bool				AddSeat				(LPCSTR bone_name);
	//	Трансформ места водителя (driver_position/driver_direction либо
	//	кость driver_place) - нужен для автоматического места пассажира.
	bool				DriverSeatTransform	(Fmatrix& result);

private:
	CCar*				m_car		= nullptr;
	xr_vector<SSeat>	m_seats;
	bool				m_inited	= false;
};
