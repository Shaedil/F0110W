import XCTest
@testable import M0110HUD

final class ChargeTrendTests: XCTestCase {
    private let t0 = Date(timeIntervalSince1970: 1_000_000)
    private func at(_ minutes: Double) -> Date { t0.addingTimeInterval(minutes * 60) }

    func testFlatReadingIsNotCharging() {
        var trend = ChargeTrend()
        trend.battery(8, at: at(0))
        trend.battery(8, at: at(40))
        XCTAssertFalse(trend.isCharging(at: at(40)))
    }

    func testRiseAfterLongFlatStretchIsCharging() {
        var trend = ChargeTrend()
        trend.battery(8, at: at(0))
        trend.battery(9, at: at(46))
        XCTAssertTrue(trend.isCharging(at: at(46)))
        XCTAssertTrue(trend.isCharging(at: at(60)))
        XCTAssertFalse(trend.isCharging(at: at(61)))
    }

    func testEachRiseExtendsIt() {
        var trend = ChargeTrend()
        trend.battery(8, at: at(0))
        trend.battery(9, at: at(4))
        trend.battery(10, at: at(10))
        XCTAssertTrue(trend.isCharging(at: at(24)))
        XCTAssertEqual(trend.expiresAt, at(25))
    }

    func testDropEndsIt() {
        var trend = ChargeTrend()
        trend.battery(50, at: at(0))
        trend.battery(51, at: at(5))
        trend.battery(50, at: at(7))
        XCTAssertFalse(trend.isCharging(at: at(7)))
    }

    func testBigJumpIsNotCharging() {
        var trend = ChargeTrend()
        trend.battery(17, at: at(0))
        trend.battery(75, at: at(1))
        XCTAssertFalse(trend.isCharging(at: at(1)))
    }

    func testNoComparisonAcrossDisconnect() {
        var trend = ChargeTrend()
        trend.battery(40, at: at(0))
        trend.disconnected()
        trend.battery(42, at: at(30))
        XCTAssertFalse(trend.isCharging(at: at(30)))
    }

    func testDisconnectKeepsRecentRise() {
        var trend = ChargeTrend()
        trend.battery(40, at: at(0))
        trend.battery(41, at: at(5))
        trend.disconnected()
        trend.battery(41, at: at(6))
        XCTAssertTrue(trend.isCharging(at: at(6)))
    }

    func testKeysResumedIsCharging() {
        var trend = ChargeTrend()
        trend.battery(8, at: at(0))
        trend.keysResumed(at: at(1))
        XCTAssertTrue(trend.isCharging(at: at(2)))
    }
}
