import evidence

BROWSER_PRODUCER = "web"


def complete(log, expectation):
    lost = log.of_kind("lost")
    if lost:
        refused = sum(record.get("count", 0) for record in lost)
        return evidence.failed(
            f"the log refused {refused} records",
            [record.line for record in lost])
    browser = log.header.get("producer") == BROWSER_PRODUCER
    if (expectation.needs_port() and not browser
            and not log.of_kind("port_attached")):
        return evidence.failed(
            "a required rule needs port records and the port wrote none")
    return evidence.passed()


CHECKS = {"C0": complete}
