"""Required fixture preconditions for unittest classes and methods."""
import functools


def require(condition, reason):
    """Fail a test when its build prerequisite is absent."""
    def decorate(target):
        if isinstance(target, type):
            original = target.setUpClass.__func__

            @classmethod
            def set_up(cls):
                if not condition:
                    raise AssertionError(reason)
                original(cls)

            target.setUpClass = set_up
            return target

        @functools.wraps(target)
        def checked(*args, **kwargs):
            if not condition:
                raise AssertionError(reason)
            return target(*args, **kwargs)
        return checked
    return decorate
